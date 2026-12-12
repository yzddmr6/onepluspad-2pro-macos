// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <array>
#include <fstream>
#include <vector>

#include "ir3/ir3_compiler.h"
#include "ir3/ir3_shader.h"
#include "util/mesa-blake3.h"
#include "vulkan/vulkan_core.h"

#include "test_pack.inc"
#include "global_shader.inc"

// Only the Turnip fields accessed by the pack code are needed without a Vulkan device.
struct tu6_global { uint32_t shaders[TU_BLIT_SHADER_SIZE]; };
struct tu_physical_device { struct fd_dev_id dev_id; };
struct tu_shader { struct ir3_shader_variant *variant; };
struct tu_device {
   struct tu_physical_device *physical_device;
   struct ir3_compiler *compiler;
   struct ir3_shader_variant *global_shader_variants[GLOBAL_SH_COUNT];
   struct tu_shader *empty_fs, *empty_fs_fdm;
   void *builtin_cache_owner;
   struct ir3_shader_variant *builtin_variants[GLOBAL_SH_COUNT + 2];
};

#define VK_FROM_HANDLE(type, name, handle) auto *name = reinterpret_cast<struct type *>(handle)
#define TU_BUILTIN_PACK_HEADER "test_pack.inc"

static int allocations_until_oom = -1;

extern "C" void *__real_realloc(void *, size_t);
extern "C" void *__real_rzalloc_size(const void *, size_t);
extern "C" void *__real_ralloc_memdup(const void *, const void *, size_t);

static bool
fail_allocation()
{
   return allocations_until_oom >= 0 && allocations_until_oom-- == 0;
}

extern "C" void *
__wrap_realloc(void *ptr, size_t size)
{
   return fail_allocation() ? nullptr : __real_realloc(ptr, size);
}

extern "C" void *
__wrap_rzalloc_size(const void *ctx, size_t size)
{
   return fail_allocation() ? nullptr : __real_rzalloc_size(ctx, size);
}

extern "C" void *
__wrap_ralloc_memdup(const void *ctx, const void *ptr, size_t size)
{
   return fail_allocation() ? nullptr : __real_ralloc_memdup(ctx, ptr, size);
}
#include "builtin_codec.inc"

static void
set_metadata(struct ir3_shader_variant &v, uint32_t marker, uint32_t *words)
{
   v.info.size = 128;
   v.info.sizedwords = 32;
   v.instrlen = 1;
   v.branchstack = marker;
   v.bin = words;
   v.constlen = 1;
   v.imm_state = {4, 3, words};
}

static void
check_metadata(const ir3_shader_variant *actual, const ir3_shader_variant &expected, bool preamble)
{
   assert(actual->type == expected.type && actual->mergedregs == expected.mergedregs);
   assert(actual->compiler == expected.compiler);
   assert(!memcmp(&actual->key, &expected.key, sizeof(actual->key)));
   assert(!memcmp(VARIANT_CACHE_PTR(actual), VARIANT_CACHE_PTR(&expected), VARIANT_CACHE_SIZE));
   assert(!memcmp(actual->bin, expected.bin, expected.info.size));
   assert(!memcmp(actual->const_state, expected.const_state, sizeof(*actual->const_state)));
   if (preamble) {
      assert(!actual->imm_state.size && !actual->imm_state.count && !actual->imm_state.values);
   } else {
      assert(actual->imm_state.size == 4 && actual->imm_state.count == 4);
      assert(!memcmp(actual->imm_state.values, expected.imm_state.values, sizeof(uint32_t) * 4));
   }
}

static void
check_fallback(tu_device &dev, const std::vector<uint8_t> &bytes)
{
   assert(tu_validate_builtin_shader_pack(reinterpret_cast<VkDevice>(&dev),
                                          bytes.size(), bytes.data()) == VK_ERROR_INITIALIZATION_FAILED);
   assert(load_pack(&dev, bytes.data(), bytes.size()) == VK_SUCCESS);
   assert(!dev.builtin_cache_owner);
   for (auto *v : dev.builtin_variants)
      assert(!v);
}

static std::vector<uint8_t>
round_trip(bool preamble)
{
   // A630 has serialized immediates, A830 uploads constants via its preamble.
   tu_physical_device physical{{preamble ? 830u : 630u, preamble ? 0x44050001u : 0u}};
   struct fd_dev_info gpu = fd_dev_info(&physical.dev_id);
   assert(gpu.chip && !gpu.has_feature_overrides && gpu.props.load_shader_consts_via_preamble == preamble);
   struct ir3_compiler compiler{};
   compiler.info = &gpu;
   compiler.instr_align = 16;
   compiler.const_upload_unit = 4;
   compiler.max_const_geom = compiler.max_const_frag = 64;
   tu_device dev{};
   dev.physical_device = &physical;
   dev.compiler = &compiler;
   std::array<ir3_shader_variant, variant_count> originals{};
   std::array<ir3_shader_variant, 3> binning{};
   std::array<struct ir3_const_state, variant_count> constants{};
   uint32_t draw_words[64] = {0x01234567, 0x89abcdef, 0, 0xd0d0d0d0};
   uint32_t binning_words[32] = {0xfedcba98, 0x76543210, 0, 0xd0d0d0d0};
   draw_words[192 / sizeof(uint32_t)] = 0xc0decafe;
   for (unsigned i = 0; i < variant_count; ++i) {
      auto &v = originals[i];
      v.compiler = &compiler;
      v.type = i < binning.size() ? MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT;
      v.mergedregs = i % 2;
      constants[i].consts_ubo.idx = -1;
      v.const_state = &constants[i];
      set_metadata(v, 1 + i, draw_words);
      if (i == GLOBAL_SH_FS_BLIT) {
         v.total_in = 3;
         v.inputs_count = 1;
         v.inputs[0].slot = VARYING_SLOT_VAR0;
         v.inputs[0].bary = true;
         v.inputs[0].compmask = 0x7;
      }
      if (i < binning.size()) {
         v.inputs_count = 1;
         v.inputs[0].slot = SYSTEM_VALUE_VERTEX_ID;
         v.inputs[0].sysval = true;
         v.outputs_count = 1;
         v.outputs[0].slot = VARYING_SLOT_POS;
         auto &b = binning[i];
         b = v;
         b.binning_pass = true;
         b.nonbinning = &v;
         v.binning = &b;
         set_metadata(b, 100 + i, binning_words);
      }
      if (i < GLOBAL_SH_COUNT)
         dev.global_shader_variants[i] = &v;
   }
   tu_shader empty{&originals[GLOBAL_SH_COUNT]}, empty_fdm{&originals[GLOBAL_SH_COUNT + 1]};
   // The empty shaders carry the full binary; global shaders upload instructions only.
   auto &with_constants = *empty.variant;
   // A full group plus all four trailing NOPs, then an aligned constant upload.
   with_constants.info.sizedwords = 40;
   with_constants.info.constant_data_offset = 192;
   with_constants.constant_data_size = 64;
   with_constants.info.size = 256;
   // Two instruction groups with the tail NOPs inside the second group.
   empty_fdm.variant->instrlen = 2;
   empty_fdm.variant->info.sizedwords = 64;
   empty_fdm.variant->info.size = 256;
   dev.empty_fs = &empty;
   dev.empty_fs_fdm = &empty_fdm;
   auto handle = reinterpret_cast<VkDevice>(&dev);
   size_t size = 0;
   auto export_pack = [&] {
      size_t bytes = 0;
      assert(tu_export_builtin_shader_pack(handle, &bytes, nullptr) == VK_SUCCESS);
      std::vector<uint8_t> pack(bytes);
      assert(tu_export_builtin_shader_pack(handle, &bytes, pack.data()) == VK_SUCCESS &&
             bytes == pack.size());
      return pack;
   };
   auto pack = export_pack();

   auto check_override = [&] {
      assert(tu_export_builtin_shader_pack(handle, &size, nullptr) == VK_ERROR_INITIALIZATION_FAILED);
      check_fallback(dev, pack);
   };
   for (const char *path : {"overrides", ""}) {
      ir3_shader_override_path = path;
      check_override();
   }
   ir3_shader_override_path = nullptr;
   ir3_shader_debug = IR3_DBG_SHADER_INTERNAL;
   check_override();
   ir3_shader_debug = {};
   for (ir3_shader_gcm = 1; ir3_shader_gcm <= 2; ++ir3_shader_gcm)
      check_override();
   ir3_shader_gcm = 0;
   // Run the actual Mesa resolver. This codegen switch is outside TUBUILT1.
   assert(!setenv("FD_DEV_FEATURES", gpu.props.has_scalar_alu ? "has_scalar_alu=0" : "has_scalar_alu=1", 1));
   auto overridden = fd_dev_info(&physical.dev_id);
   assert(!unsetenv("FD_DEV_FEATURES"));
   assert(overridden.has_feature_overrides && gpu.props.has_scalar_alu != overridden.props.has_scalar_alu);
   compiler.info = &overridden;
   check_override();
   compiler.info = &gpu;
   assert(load_pack(&dev, pack.data(), pack.size()) == VK_SUCCESS && dev.builtin_cache_owner);
   for (unsigned i = 0; i < variant_count; ++i) {
      check_metadata(dev.builtin_variants[i], originals[i], preamble);
      if (i < binning.size()) {
         const auto *b = dev.builtin_variants[i]->binning;
         assert(b && b->binning_pass && b->nonbinning == dev.builtin_variants[i] && b->const_state == dev.builtin_variants[i]->const_state);
         check_metadata(b, binning[i], preamble);
      } else {
         assert(!dev.builtin_variants[i]->binning);
      }
   }
   ralloc_free(dev.builtin_cache_owner);
   dev.builtin_cache_owner = nullptr;
   memset(dev.builtin_variants, 0, sizeof(dev.builtin_variants));

   auto reject = [&](auto &field, auto invalid) {
      const auto saved = field;
      field = invalid;
      const auto bad = export_pack();
      check_fallback(dev, bad);
      field = saved;
   };
   auto &vs = originals[0];
   auto &fs = originals[GLOBAL_SH_FS_BLIT];
   reject(vs.outputs_count, ARRAY_SIZE(vs.outputs) + 1);
   reject(fs.inputs_count, ARRAY_SIZE(fs.inputs) + 1);
   reject(binning[0].inputs_count, ARRAY_SIZE(binning[0].inputs) + 1);
   reject(vs.attr_in, 1);
   reject(vs.pvtmem_per_wave, true);
   reject(binning[0].pvtmem_size, 512);
   reject(empty.variant->pvtmem_size, 1);
   reject(empty_fdm.variant->pvtmem_size, UINT32_MAX);
   reject(fs.num_sampler_prefetch, ARRAY_SIZE(fs.sampler_prefetch) + 1);
   reject(fs.total_in, 129);
   reject(fs.inputs[0].inloc, 128);
   reject(fs.info.sizedwords, UINT32_MAX);
   // An even count whose byte size would wrap to zero in 32 bits.
   reject(empty_fdm.variant->info.sizedwords, UINT32_MAX / sizeof(uint32_t) + 1);
   reject(compiler.instr_align, 0);
   reject(compiler.const_upload_unit, 0);
   reject(vs.info.size, 136);
   reject(binning[0].instrlen, 0u);
   reject(empty_fdm.variant->instrlen, 1u);
   reject(with_constants.info.sizedwords, 42u); // one slot beyond the four trailing NOPs
   auto &push_consts = empty_fdm.variant->const_state->push_consts_type;
   for (auto mode : {IR3_PUSH_CONSTS_PER_STAGE, IR3_PUSH_CONSTS_SHARED, IR3_PUSH_CONSTS_SHARED_PREAMBLE})
      reject(push_consts, mode);
   // The IR3 writer copies const_state as bytes, including an unknown enum value.
   memset(&push_consts, 0xff, sizeof(push_consts));
   check_fallback(dev, export_pack());
   push_consts = IR3_PUSH_CONSTS_NONE;
   reject(with_constants.info.constant_data_offset, 188);
   reject(with_constants.constant_data_size, 60);
   reject(with_constants.constant_data_size, with_constants.info.size + 1);
   reject(fs.const_state->ubo_state.num_enabled,
          ARRAY_SIZE(fs.const_state->ubo_state.range) + 1);
   if (!preamble) {
      reject(fs.imm_state.size, 3);
      reject(binning[0].imm_state.size, 0);
   }

   // Recompute the digest so truncation is rejected by the record reader.
   auto truncated = pack;
   truncated.resize(truncated.size() - 1);
   const size_t digest_at = truncated.size() - BLAKE3_OUT_LEN;
   _mesa_blake3_compute(truncated.data(), digest_at, truncated.data() + digest_at);
   check_fallback(dev, truncated);
   auto corrupted = pack;
   corrupted.back() ^= 1;
   check_fallback(dev, corrupted);
   // Mesa's writer aligns record headers and BLAKE3 covers the full body.
   // Rehash each mutation to exercise the production record/identity checks.
   struct blob header;
   blob_init(&header);
   identity(&dev, &header);
   const size_t first = header.size;
   blob_finish(&header);
   auto record_length = [&](size_t record) {
      uint32_t length;
      memcpy(&length, &pack[record + 4], sizeof(length));
      return length;
   };
   size_t last = first;
   for (unsigned i = 1; i < variant_count; ++i)
      last = align(last + 8 + record_length(last), 4);
   // Change record bytes directly so neither Mesa's writer nor the test reads
   // an invalid C++ bool. The IR3 prefix is key, aligned stage, then mergedregs.
   const size_t tail = first + 8 + align(sizeof(vs.key), 4) + sizeof(uint32_t) + 1;
   const auto reject_bool_byte = [&](size_t field) {
      auto invalid = pack;
      invalid[field] = 2;
      const size_t body = invalid.size() - BLAKE3_OUT_LEN;
      _mesa_blake3_compute(invalid.data(), body, invalid.data() + body);
      check_fallback(dev, invalid);
   };
   const bool *const fields[] = {
      &vs.pvtmem_per_wave, &vs.info.double_threadsize, &vs.writes_pos,
      &vs.outputs[0].half, &vs.sampler_prefetch[0].bindless, &vs.mergedregs,
   };
   for (const bool *field : fields)
      reject_bool_byte(tail + (reinterpret_cast<const char *>(field) - VARIANT_CACHE_PTR(&vs)));
   const auto &range = vs.const_state->ubo_state.range[0];
   reject_bool_byte(tail + VARIANT_CACHE_SIZE + vs.info.size +
                    (reinterpret_cast<const char *>(&range.ubo.global) -
                     reinterpret_cast<const char *>(vs.const_state)));
   struct { size_t offset; uint32_t invalid; } cases[] = {
      {0, 0},                            // magic
      {8, 2},                            // version
      {12, variant_count + 1},           // future variant count
      {16, 0},                           // source ID
      {first, 1},                        // wrong index
      {first + 4, 0},                    // zero length
      {first + 4, max_variant_size + 1}, // above per-record cap
      {first + 4, record_length(first) + 8}, // consumes the next header
      {last, variant_count - 2},         // earlier variants decoded successfully
      {last + 4, record_length(last) + 1}, // crosses the end of the body
   };
   for (const auto &c : cases) {
      corrupted = pack;
      memcpy(&corrupted[c.offset], &c.invalid, sizeof(c.invalid));
      const size_t body = corrupted.size() - BLAKE3_OUT_LEN;
      _mesa_blake3_compute(corrupted.data(), body, corrupted.data() + body);
      check_fallback(dev, corrupted);
   }
   ++physical.dev_id.chip_id;
   check_fallback(dev, pack);
   --physical.dev_id.chip_id;

   for (int i = 0; i < (preamble ? 5 : 6); ++i) {
      allocations_until_oom = i;
      assert(load_pack(&dev, pack.data(), pack.size()) == VK_ERROR_OUT_OF_HOST_MEMORY);
      assert(allocations_until_oom == -1 && !dev.builtin_cache_owner);
      for (auto *v : dev.builtin_variants)
         assert(!v);
   }
   allocations_until_oom = 0;
   assert(tu_export_builtin_shader_pack(handle, &size, nullptr) == VK_ERROR_OUT_OF_HOST_MEMORY);

   // Bisection is initialized once per process. Exercise it after ordinary loads.
   if (preamble) {
      assert(!setenv("IR3_SHADER_BISECT_LO", "0", 1));
      ir3_shader_bisect_init();
      assert(ir3_shader_bisect_need_shader_key());
      check_override();
      assert(!unsetenv("IR3_SHADER_BISECT_LO"));
      return pack;
   }

   std::vector<uint32_t> large(max_variant_size / sizeof(uint32_t));
   fs.bin = large.data();
   fs.info.size = max_variant_size;
   assert(tu_export_builtin_shader_pack(handle, &size, nullptr) == VK_ERROR_INITIALIZATION_FAILED);
   for (unsigned i = GLOBAL_SH_FS_BLIT; i < variant_count; ++i) {
      originals[i].bin = large.data();
      originals[i].info.size = max_variant_size - 4096;
   }
   assert(tu_export_builtin_shader_pack(handle, &size, nullptr) == VK_ERROR_INITIALIZATION_FAILED);
   return pack;
}

#ifdef TEST_A830_PACK
// Match the A830 compiler options in tu_CreateDevice for the offline device export.
static void
check_a830_export()
{
   tu_physical_device physical{{830, 0x44050001}};
   const struct fd_dev_info gpu = fd_dev_info(&physical.dev_id);
   assert(gpu.chip && !gpu.has_feature_overrides && gpu.props.load_shader_consts_via_preamble);
   struct ir3_compiler compiler{};
   compiler.info = &gpu;
   compiler.instr_align = 16;
   compiler.const_upload_unit = 4;
   compiler.max_const_geom = compiler.max_const_frag = 512;
   compiler.options.push_ubo_with_preamble = compiler.options.disable_cache = true;
   compiler.options.storage_16bit = compiler.options.storage_8bit = true;
   compiler.options.shared_push_consts = compiler.options.lower_draw_id = true;
   compiler.options.bindless_fb_read_descriptor = compiler.options.bindless_fb_read_slot = -1;
   compiler.options.uche_trap_base = 0x1fffffffff000ull;
   tu_device dev{};
   dev.physical_device = &physical;
   dev.compiler = &compiler;
   assert(tu_builtin_pack_load(&dev) == VK_SUCCESS && dev.builtin_cache_owner);
   tu_shader empty{}, fdm{};
   dev.empty_fs = &empty;
   dev.empty_fs_fdm = &fdm;
   for (unsigned i = 0; i < variant_count; ++i) {
      auto *v = dev.builtin_variants[i];
      assert(v && v->bin && v->info.sizedwords && v->compiler == &compiler);
      assert(v->type == (i <= GLOBAL_SH_VS_CLEAR ? MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT));
      if (i <= GLOBAL_SH_VS_CLEAR)
         assert(v->binning && v->binning->bin && v->binning->nonbinning == v);
      if (i < GLOBAL_SH_COUNT)
         dev.global_shader_variants[i] = v;
      else
         (i == GLOBAL_SH_COUNT ? empty : fdm).variant = v;
   }
   std::vector<uint8_t> output(sizeof(tu_builtin_pack_bytes));
   size_t size = output.size();
   assert(tu_export_builtin_shader_pack(reinterpret_cast<VkDevice>(&dev), &size, output.data()) == VK_SUCCESS);
   assert(size == output.size() && !memcmp(output.data(), tu_builtin_pack_bytes, size));
   ralloc_free(dev.builtin_cache_owner);
   printf("A830 pack installed %u variants and re-exported %zu identical bytes\n", variant_count, size);
}
#endif

int main(int argc, char **argv)
{
   assert(argc == 2);
#ifdef TEST_A830_PACK
   check_a830_export();
#endif
   round_trip(false);
   auto pack = round_trip(true);
   std::ofstream output(argv[1], std::ios::binary);
   output.write(reinterpret_cast<const char *>(pack.data()), pack.size());
   output.close();
   assert(output.good());
}
