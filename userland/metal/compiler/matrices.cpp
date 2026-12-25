// SPDX-License-Identifier: BSD-2-Clause-Patent
// Metal's simdgroup matrices, 8x8 numbers that the 32 threads of a simdgroup hold together: a <64 x T> of AIR is the two that a thread
// has. Which these are is Apple's choice, since PyTorch's kernels take them from its GPUs by thread: bits 0 and 3 of the lane are the
// column by twos, bits 1, 2 and 4 the row.
#include "builtins.h"

namespace compiler {

namespace {

struct Place {
    nir_def *row, *pair;                               // the thread's numbers are in columns 2 * pair and 2 * pair + 1

    explicit Place(nir_builder *b) {
        nir_def *lane = nir_load_subgroup_invocation(b);
        auto bits = [&](unsigned mask, unsigned right) { return nir_ushr_imm(b, nir_iand_imm(b, lane, mask), right); };
        row = nir_ior(b, bits(6, 1), bits(16, 2));
        pair = nir_ior(b, bits(1, 0), bits(8, 2));
    }
};

// What the thread has whose row and pair are ROW and PAIR away from this one's by exclusive or. The GPU has an instruction for that, and
// a faster one within the quad.
nir_def *fromThread(nir_builder *b, nir_def *x, unsigned row, unsigned pair) {
    if (const unsigned distance = (row & 3) << 1 | (row & 4) << 2 | (pair & 2) << 2) x = nir_shuffle_xor(b, x, nir_imm_int(b, distance));
    return pair & 1 ? nir_quad_swap_horizontal(b, x) : x;
}

// Where in memory two neighbours in a row of the matrix are. The operands after the POINTER are the numbers in a row of memory, where the
// matrix starts by column and row, and whether it is transposed. Since macOS 27 they are what the compiler makes of these, each for the
// columns and the rows of the matrix: how many there are, how far apart they lie, and where the matrix starts.
struct Cells {
    nir_deref_instr *both = nullptr, *each[2]{};       // both when they are neighbours in memory too

    Cells(const Call &c, unsigned pointer, llvm::Type *number, nir_def *row, nir_def *pair) {
        auto *b = c.b();
        auto lanes = [&](unsigned i) {
            auto *v = llvm::dyn_cast<llvm::FixedVectorType>(c.operand(pointer + i)->getType());
            return v ? v->getNumElements() : 1;
        };
        if (c.count() != pointer + 4 || lanes(2) != 2 || lanes(1) != lanes(3)) c.refuse("has operands that are not known");
        nir_def *step[2], *start[2];
        if (lanes(1) == 2) {
            for (unsigned n = 0; n < 2; ++n) step[n] = nir_channel(b, c.def(pointer + 2), n), start[n] = nir_channel(b, c.def(pointer + 3), n);
        } else {
            nir_def *stride = c.def(pointer + 1), *one = nir_imm_int64(b, 1);
            for (unsigned n = 0; n < 2; ++n) step[n] = n ? stride : one, start[n] = nir_channel(b, c.def(pointer + 2), n);
            if (auto *flag = llvm::dyn_cast<llvm::ConstantInt>(c.operand(pointer + 3))) {
                if (!flag->isZero()) std::swap(step[0], step[1]), std::swap(start[0], start[1]);
            } else for (nir_def **pick : {step, start}) {
                nir_def *transposed = c.def(pointer + 3), *first = pick[0];
                pick[0] = nir_bcsel(b, transposed, pick[1], first);
                pick[1] = nir_bcsel(b, transposed, first, pick[1]);
            }
        }
        auto cell = [&](unsigned n) {
            nir_def *x = nir_iadd(b, start[0], nir_u2u64(b, nir_iadd_imm(b, nir_ishl_imm(b, pair, 1), n))), *y = nir_iadd(b, start[1], nir_u2u64(b, row));
            return c.t.numberAt(c.operand(pointer), number, nir_iadd(b, nir_imul(b, y, step[1]), nir_imul(b, x, step[0])));
        };
        each[0] = cell(0);
        const nir_scalar apart = nir_scalar_chase_movs(nir_get_scalar(step[0], 0));
        if (nir_scalar_is_const(apart) && nir_scalar_as_uint(apart) == 1) {
            const unsigned bytes = number->getScalarSizeInBits() / 8;
            const auto *two = glsl_vector_type(glsl_get_base_type(each[0]->type), 2);
            both = nir_build_deref_cast_with_alignment(b, &each[0]->def, each[0]->modes, two, 2 * bytes, bytes, 0);
        } else each[1] = cell(1);
    }
};

}  // namespace

Value loadMatrix(const Call &c) {
    auto *b = c.b();
    const Place place(b);
    const Cells cells(c, 0, c.call.getType()->getScalarType(), place.row, place.pair);
    return {cells.both ? nir_load_deref(b, cells.both) : nir_vec2(b, nir_load_deref(b, cells.each[0]), nir_load_deref(b, cells.each[1]))};
}

Value storeMatrix(const Call &c) {
    auto *b = c.b();
    const Place place(b);
    const Cells cells(c, 1, c.operand(0)->getType()->getScalarType(), place.row, place.pair);
    nir_def *x = c.def(0);
    if (cells.both) nir_store_deref(b, cells.both, x, 3);
    else for (unsigned n = 0; n < 2; ++n) nir_store_deref(b, cells.each[n], nir_channel(b, x, n), 1);
    return {};
}

Value diagonalMatrix(const Call &c) {
    auto *b = c.b();
    const Place place(b);
    nir_def *x = c.def(0), *zero = nir_imm_zero(b, 1, x->bit_size);
    nir_def *here = nir_ieq(b, nir_ushr_imm(b, place.row, 1), place.pair), *odd = nir_i2b(b, nir_iand_imm(b, place.row, 1));
    return {nir_vec2(b, nir_bcsel(b, nir_iand(b, here, nir_inot(b, odd)), x, zero), nir_bcsel(b, nir_iand(b, here, odd), x, zero))};
}

Value filledMatrix(const Call &c) { return {nir_replicate(c.b(), c.def(0), 2)}; }

// a * b + c. The thread's row of a comes from the threads that share it, its two columns of b from those that share them: step M takes row
// r ^ M of b, where r is the thread's own, times number r ^ M of the row of a.
Value multiplyMatrices(const Call &c) {
    auto *b = c.b();
    auto *result = c.call.getType()->getScalarType();
    auto typeOf = [&](unsigned i) { return c.operand(i)->getType()->getScalarType(); };
    const bool halves = result->isHalfTy() && typeOf(0)->isHalfTy() && typeOf(1)->isHalfTy() && typeOf(2)->isHalfTy();
    auto *number = halves ? result : llvm::Type::getFloatTy(result->getContext());
    auto operand = [&](unsigned i) { return convertFloat(b, c.def(i), typeOf(i), number); };

    const Place place(b);
    // pairs[n] is to be columns 2n ^ r and its neighbour. It comes from the pair that is n ^ DISTANCE away from the thread's own.
    nir_def *distance = nir_ixor(b, place.pair, nir_ushr_imm(b, place.row, 1)), *odd = nir_i2b(b, nir_iand_imm(b, place.row, 1));
    nir_def *left = operand(0), *right = operand(1), *sum = operand(2), *pairs[4];
    for (unsigned n = 0; n < 4; ++n) pairs[n] = fromThread(b, left, 0, n);
    for (unsigned bit = 1; bit < 4; bit <<= 1) {
        nir_def *swap = nir_i2b(b, nir_iand_imm(b, distance, bit));
        for (unsigned n = 0; n < 4; ++n) {
            if (n & bit) continue;
            nir_def *low = pairs[n], *high = pairs[n | bit];
            pairs[n] = nir_bcsel(b, swap, high, low);
            pairs[n | bit] = nir_bcsel(b, swap, low, high);
        }
    }
    for (unsigned step = 0; step < 8; ++step) {
        nir_def *factor = nir_bcsel(b, odd, nir_channel(b, pairs[step / 2], ~step & 1), nir_channel(b, pairs[step / 2], step & 1));
        sum = nir_fadd(b, nir_fmul(b, nir_replicate(b, factor, 2), fromThread(b, right, step, 0)), sum);
    }
    return {convertFloat(b, sum, number, result)};
}

}  // namespace compiler
