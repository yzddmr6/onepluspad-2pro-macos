// SPDX-License-Identifier: BSD-2-Clause-Patent
// The functions AIR leaves to the back end, air.* and llvm.*. One table names them all; a call that is not in it is refused.
#pragma once
#include "translator.h"

namespace compiler {

struct Call {
    Translator &t;
    const llvm::CallInst &call;
    llvm::StringRef name;                              // without its "air."

    nir_builder *b() const { return &t.b; }
    unsigned count() const { return call.arg_size(); }
    const llvm::Value *operand(unsigned i) const { return call.getArgOperand(i); }
    nir_def *def(unsigned i) const { return t.def(operand(i)); }
    std::optional<uint64_t> constant(unsigned i) const;
    uint64_t immediate(unsigned i) const;              // refuses what is not constant
    [[noreturn]] void refuse(const std::string &why = "is not supported") const;
};

Value emitBuiltin(Translator &, const llvm::CallInst &, llvm::StringRef name);

// from and to: 'u', 's' or 'f'. A one-bit integer is a NIR boolean.
nir_def *convertNumber(nir_builder *, nir_def *, char from, char to, unsigned bits);
nir_def *convertFloat(nir_builder *, nir_def *, const llvm::Type *from, const llvm::Type *to);        // bfloat is 16 bits of integer

// matrices.cpp
Value loadMatrix(const Call &);
Value storeMatrix(const Call &);
Value diagonalMatrix(const Call &);
Value filledMatrix(const Call &);
Value multiplyMatrices(const Call &);

// texture.cpp
Value emitTexture(const Call &);

}  // namespace compiler
