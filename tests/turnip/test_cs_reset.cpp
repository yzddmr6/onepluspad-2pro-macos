// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define COND(cond, flag) ((cond) ? (flag) : 0)
#define unlikely(cond) (cond)
#define TU_RMV(...)
#define mesa_loge(...)
#define UNREACHABLE(msg) abort()
#define RENDER_MODE_CP_COND_REG_EXEC_1_DWORDS(value) (value)
#define pm4_pkt4_hdr(reg, count) 0u
#define pm4_pkt7_hdr(op, count) 0u
#define align(value, alignment) (((value) + (alignment) - 1) & ~((alignment) - 1))

enum cp_cond_function { CP_UNUSED };
enum tu_bo_alloc_flags { TU_BO_ALLOC_GPU_READ_ONLY = 1, TU_BO_ALLOC_ALLOW_DUMP = 2 };
enum VkResult { VK_SUCCESS, VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY };
constexpr int CP_COND_REG_EXEC = 0;
struct tu_device {
   bool fail_alloc = false, fail_map = false;
   unsigned live = 0;
};
struct tu_bo {
   void *map;
   uint32_t size;
   uint64_t iova;
};
struct tu_suballoc_bo { tu_bo *bo; uint32_t size; };
static void *tu_suballoc_bo_map(tu_suballoc_bo *sub) { return sub->bo->map; }
static tu_bo *tu_bo_get_ref(tu_bo *bo) { return bo; }
static int tu_bo_ib1_flags(tu_device *) { return 0; }
static VkResult tu_bo_init_new(tu_device *dev, void *, tu_bo **out, uint32_t size,
                               tu_bo_alloc_flags, const char *)
{
   if (dev->fail_alloc)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   *out = new tu_bo{new uint32_t[size / sizeof(uint32_t)], size, 0x10000};
   dev->live++;
   return VK_SUCCESS;
}
static VkResult tu_bo_map(tu_device *dev, tu_bo *, void *)
{
   return dev->fail_map ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
}
static void tu_bo_finish(tu_device *dev, tu_bo *bo)
{
   delete[] static_cast<uint32_t *>(bo->map);
   delete bo;
   dev->live--;
}

#include "cs.inc"

static void check_empty_reset(tu_cs *cs)
{
   tu_cs_reset(cs);
   assert(cs->status == VK_SUCCESS && !cs->writeable && !cs->entry_count);
   assert(!cs->start && !cs->cur && !cs->reserved_end && !cs->end);
}

static void check_reuse(tu_cs_mode mode)
{
   tu_device dev;
   tu_cs cs;
   tu_cs_init(&cs, &dev, mode, 16, "reset");
   dev.fail_alloc = true;
   assert(tu_cs_reserve_space(&cs, 1) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
   assert(cs.read_only.bos && !cs.read_only.bo_count);
   if (mode == TU_CS_MODE_GROW) {
      tu_cs_emit(&cs, 42);
      tu_cs_end(&cs);
   }
   assert(tu_cs_get_cur_iova(&cs) == 0 && cs.status == VK_ERROR_OUT_OF_DEVICE_MEMORY);
   check_empty_reset(&cs);
   dev.fail_alloc = false;
   dev.fail_map = true;
   assert(tu_cs_reserve_space(&cs, 1) == VK_ERROR_OUT_OF_HOST_MEMORY);
   assert(!dev.live);
   check_empty_reset(&cs);
   dev.fail_map = false;
   if (mode == TU_CS_MODE_SUB_STREAM) {
      tu_cs_memory memory;
      assert(tu_cs_alloc(&cs, 2, 1, &memory) == VK_SUCCESS);
      assert(memory.map == cs.read_only.bos[0]->map && memory.iova == cs.read_only.bos[0]->iova);
   } else {
      tu_cs_begin(&cs);
      tu_cs_reserve(&cs, 1);
      tu_cs_emit(&cs, 7);
      tu_bo *retained = cs.read_only.bos[0];
      tu_cs_set_writeable(&cs, true);
      dev.fail_alloc = true;
      tu_cs_reserve(&cs, 1);
      tu_cs_set_writeable(&cs, false);
      assert(cs.status == VK_ERROR_OUT_OF_DEVICE_MEMORY && cs.writeable);
      tu_cs_reset(&cs);
      assert(!cs.writeable && !cs.entry_count && cs.cur == retained->map);
      tu_cs_begin(&cs);
      tu_cs_reserve(&cs, 1);
      assert(tu_cs_get_cur_iova(&cs) == retained->iova);
      tu_cs_emit(&cs, 8);
      tu_cs_end(&cs);
      assert(cs.entry_count == 1 && cs.entries[0].bo == retained);
      assert(static_cast<uint32_t *>(retained->map)[0] == 8);
   }
   tu_cs_finish(&cs);
   assert(!dev.live);
}

static void check_writable_only_failure()
{
   tu_device dev;
   tu_cs cs;
   tu_cs_init(&cs, &dev, TU_CS_MODE_GROW, 16, "rw-only");
   tu_cs_set_writeable(&cs, true);
   tu_cs_begin(&cs);
   tu_cs_reserve(&cs, 1);
   tu_cs_emit(&cs, 9);
   tu_bo *rw_bo = cs.read_write.bos[0];
   dev.fail_alloc = true;
   tu_cs_reserve(&cs, 32);
   tu_cs_set_writeable(&cs, false);
   assert(cs.status == VK_ERROR_OUT_OF_DEVICE_MEMORY && cs.writeable);
   assert(!cs.read_only.bo_count && cs.read_write.bo_count == 1);
   check_empty_reset(&cs);
   assert(cs.read_write.bo_count == 1 && cs.read_write.start == rw_bo->map);
   tu_cs_set_writeable(&cs, true);
   assert(cs.cur == rw_bo->map);
   tu_cs_begin(&cs);
   tu_cs_reserve(&cs, 1);
   tu_cs_emit(&cs, 10);
   tu_cs_end(&cs);
   assert(cs.entry_count == 1 && cs.entries[0].bo == rw_bo);
   assert(static_cast<uint32_t *>(rw_bo->map)[0] == 10);
   tu_cs_set_writeable(&cs, false);
   tu_cs_finish(&cs);
   assert(!dev.live);
}

int main()
{
   for (auto mode : {TU_CS_MODE_GROW, TU_CS_MODE_SUB_STREAM})
      check_reuse(mode);
   check_writable_only_failure();
   tu_device dev;
   tu_cs cs;
   uint32_t storage[4];
   tu_cs_init_external(&cs, &dev, storage, storage + 4, 0, true);
   tu_cs_fail(&cs, VK_ERROR_OUT_OF_HOST_MEMORY);
   tu_cs_reset(&cs);
   assert(cs.status == VK_SUCCESS && cs.writeable && cs.cur == storage && cs.end == storage + 4);
   tu_bo bo{storage, sizeof(storage), 0};
   tu_suballoc_bo sub{&bo, sizeof(storage)};
   tu_cs_init_suballoc(&cs, &dev, &sub);
   tu_cs_reset(&cs);
   assert(cs.status == VK_SUCCESS && cs.refcount_bo == &bo && cs.cur == storage && cs.end == storage + 4);
}
