// SPDX-License-Identifier: BSD-2-Clause-Patent
// The compiler for the tests: bitcode and key to the header of a compiled stage and the NIR of its hardware stages, each serialized
// behind its size. The GPU's own code, which nothing here can run, has to come out as well.
#include "../../../userland/metal/compiler/compiler.h"
#include "../../../userland/metal/compiler/machine_code.h"

#include <cstring>
#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/Support/MemoryBuffer.h>

#include "compiler/nir/nir_serialize.h"
#include "util/blob.h"

namespace {

struct Barrier {
    uint32_t memory, execution;
};

compiler::Translation translateStages(const void *bitcode, size_t size, const shader::CompileKey *key, shader::CompiledStage *stage) {
    static compiler::CodeGenerator generator;
    static std::string problem;
    static auto whole = compiler::Compiler::create(problem);
    auto code = whole->compile({static_cast<const uint8_t *>(bitcode), size}, *key);
    if (auto *why = std::get_if<std::string>(&code)) throw compiler::Refusal(*why);
    llvm::LLVMContext context;
    auto module = llvm::parseBitcodeFile(llvm::MemoryBufferRef(llvm::StringRef(static_cast<const char *>(bitcode), size), "function"), context);
    if (!module) throw compiler::Refusal(llvm::toString(module.takeError()));
    const auto entry = compiler::readEntryPoint(**module);
    auto result = compiler::Translator(entry, **module, *key, generator.options()).run();
    if (stage) memcpy(stage, std::get<0>(code).data(), sizeof *stage);
    return result;
}

}  // namespace

// Returns the NIR's size, or -1 with a sentence in error.
extern "C" __attribute__((visibility("default"))) int64_t translate(const void *bitcode, size_t size, const shader::CompileKey *key, shader::CompiledStage *stage, void *nir, size_t capacity, char error[512]) try {
    auto result = translateStages(bitcode, size, key, stage);
    auto *to = static_cast<uint8_t *>(nir);
    size_t written = 0;
    for (auto *s : result.stages) {
        blob bytes;
        blob_init(&bytes);
        nir_serialize(&bytes, s, false);
        ralloc_free(s);
        const uint64_t length = bytes.size;
        if (written + sizeof length + length > capacity) throw compiler::Refusal("The NIR does not fit");
        memcpy(to + written, &length, sizeof length);
        memcpy(to + written + sizeof length, bytes.data, length);
        written += sizeof length + length;
        blob_finish(&bytes);
    }
    return written;
} catch (const std::exception &e) {
    snprintf(error, 512, "%s", e.what());
    return -1;
}

// Returns the count of NIR barriers with their mesa_scope fields, or -1 on error.
extern "C" __attribute__((visibility("default"))) int64_t barriers(const void *bitcode, size_t size, const shader::CompileKey *key, Barrier *out, size_t capacity, char error[512]) try {
    auto result = translateStages(bitcode, size, key, nullptr);
    size_t count = 0;
    bool overflow = false;
    for (auto *s : result.stages) {
        if (!overflow) {
            nir_foreach_function_impl (impl, s) {
                nir_foreach_block (block, impl) {
                    nir_foreach_instr (instr, block) {
                        if (instr->type != nir_instr_type_intrinsic) continue;
                        auto *b = nir_instr_as_intrinsic(instr);
                        if (b->intrinsic != nir_intrinsic_barrier) continue;
                        if (count == capacity) {
                            overflow = true;
                            break;
                        }
                        out[count++] = {uint32_t(nir_intrinsic_memory_scope(b)), uint32_t(nir_intrinsic_execution_scope(b))};
                    }
                    if (overflow) break;
                }
                if (overflow) break;
            }
        }
        ralloc_free(s);
    }
    if (overflow) throw compiler::Refusal("Too many NIR barriers");
    return count;
} catch (const std::exception &e) {
    snprintf(error, 512, "%s", e.what());
    return -1;
}
