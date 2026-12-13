// SPDX-License-Identifier: BSD-2-Clause-Patent
// Compiles and executes the actual `gather_bits` and `tile_mad` uniform path
// extracted directly from `userland/metal/patches/simdgroup-matrix-shuffle-xor.patch`.
use std::marker::PhantomData;

type BResult<T> = Result<T, String>;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct SValue(usize);

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum BinOp {
    BitwiseAnd,
    INotEqual,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum ShuffleOp {
    Xor,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum GlslOp {
    Fma,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Form {
    F32,
    Half,
}

#[derive(Clone, Copy, Debug)]
struct TileMad {
    dim: u32,
    step: Form,
    divergent: bool,
}

#[derive(Clone, Copy, Debug)]
enum LaneVal {
    U32([u32; 64]),
    Bool([bool; 64]),
    F32([f32; 64]),
}

struct Lane {
    emu: Option<()>,
    cluster: bool,
}

impl Lane {
    // `Lane::metal` (`group.rs:320`): `L & 31` in a cluster, `L` otherwise.
    fn metal(&self, fb: &mut FunctionBuilder<'_>) -> BResult<SValue> {
        let mut out = [0u32; 64];
        for (l, slot) in out.iter_mut().enumerate().take(fb.n_lanes) {
            *slot = if self.cluster { (l as u32) & 31 } else { l as u32 };
        }
        Ok(fb.push(LaneVal::U32(out), None))
    }
}

struct FunctionBuilder<'a> {
    n_lanes: usize,
    vals: Vec<(LaneVal, Option<u32>)>,
    shuffles: Vec<(ShuffleOp, Option<u32>)>,
    round_calls: usize,
    fallback_taken: bool,
    _marker: PhantomData<&'a ()>,
}

impl<'a> FunctionBuilder<'a> {
    fn new(n_lanes: usize) -> Self {
        Self {
            n_lanes,
            vals: Vec::new(),
            shuffles: Vec::new(),
            round_calls: 0,
            fallback_taken: false,
            _marker: PhantomData,
        }
    }

    fn push(&mut self, v: LaneVal, const_u32: Option<u32>) -> SValue {
        let id = SValue(self.vals.len());
        self.vals.push((v, const_u32));
        id
    }

    fn push_f32(&mut self, arr: [f32; 64]) -> SValue {
        self.push(LaneVal::F32(arr), None)
    }

    fn get_f32(&self, v: SValue) -> [f32; 64] {
        match self.vals[v.0].0 {
            LaneVal::F32(a) => a,
            other => panic!("expected F32, got {other:?}"),
        }
    }

    fn binary(&mut self, op: BinOp, a: SValue, b: SValue) -> BResult<SValue> {
        let (LaneVal::U32(ua), LaneVal::U32(ub)) = (self.vals[a.0].0, self.vals[b.0].0) else {
            return Err("binary expects U32 operands".into());
        };
        match op {
            BinOp::BitwiseAnd => {
                let mut out = [0u32; 64];
                for i in 0..self.n_lanes {
                    out[i] = ua[i] & ub[i];
                }
                Ok(self.push(LaneVal::U32(out), None))
            }
            BinOp::INotEqual => {
                let mut out = [false; 64];
                for i in 0..self.n_lanes {
                    out[i] = ua[i] != ub[i];
                }
                Ok(self.push(LaneVal::Bool(out), None))
            }
        }
    }

    fn group_shuffle(&mut self, op: ShuffleOp, v: SValue, mask: SValue) -> BResult<SValue> {
        let const_mask = self.vals[mask.0].1;
        self.shuffles.push((op, const_mask));
        let LaneVal::F32(src) = self.vals[v.0].0 else {
            return Err("group_shuffle expects F32 value".into());
        };
        let LaneVal::U32(masks) = self.vals[mask.0].0 else {
            return Err("group_shuffle expects U32 mask".into());
        };
        let mut out = [0.0f32; 64];
        for lane in 0..self.n_lanes {
            let m = masks[lane] as usize;
            let peer = match op {
                ShuffleOp::Xor => lane ^ m,
            };
            assert_eq!(
                peer / 32,
                lane / 32,
                "shuffle mask {m} crossed 32-lane cluster boundary (lane {lane} -> {peer})"
            );
            assert!(peer < self.n_lanes, "peer {peer} out of range");
            out[lane] = src[peer];
        }
        Ok(self.push(LaneVal::F32(out), None))
    }

    fn select(&mut self, cond: SValue, t: SValue, f: SValue) -> BResult<SValue> {
        let LaneVal::Bool(c) = self.vals[cond.0].0 else {
            return Err("select expects Bool cond".into());
        };
        let (LaneVal::F32(vt), LaneVal::F32(vf)) = (self.vals[t.0].0, self.vals[f.0].0) else {
            return Err("select expects F32 arms".into());
        };
        let mut out = [0.0f32; 64];
        for i in 0..self.n_lanes {
            out[i] = if c[i] { vt[i] } else { vf[i] };
        }
        Ok(self.push(LaneVal::F32(out), None))
    }

    fn glsl(&mut self, op: GlslOp, args: &[SValue]) -> BResult<SValue> {
        assert_eq!(op, GlslOp::Fma);
        assert_eq!(args.len(), 3);
        let a = self.get_f32(args[0]);
        let b = self.get_f32(args[1]);
        let c = self.get_f32(args[2]);
        let mut out = [0.0f32; 64];
        for i in 0..self.n_lanes {
            out[i] = a[i].mul_add(b[i], c[i]);
        }
        Ok(self.push(LaneVal::F32(out), None))
    }
}

fn k(fb: &mut FunctionBuilder<'_>, value: u32) -> BResult<SValue> {
    Ok(fb.push(LaneVal::U32([value; 64]), Some(value)))
}

fn bin_k(fb: &mut FunctionBuilder<'_>, op: BinOp, a: SValue, value: u32) -> BResult<SValue> {
    let rhs = k(fb, value)?;
    fb.binary(op, a, rhs)
}

mod narrow {
    use super::{BResult, Form, FunctionBuilder, SValue};

    // Round-to-nearest-even quantization to a 10-bit significand (distinguishes `Half`
    // step rounding from `F32` accumulation so dropping `narrow::round` fails).
    pub fn round_half_like(x: f32) -> f32 {
        let bits = x.to_bits();
        let drop = bits & 0x1fff;
        let half = 0x1000;
        let mut rounded = bits & !0x1fff;
        if drop > half || (drop == half && (rounded & 0x2000) != 0) {
            rounded = rounded.wrapping_add(0x2000);
        }
        f32::from_bits(rounded)
    }

    pub fn round(fb: &mut FunctionBuilder<'_>, step: Form, v: SValue) -> BResult<SValue> {
        fb.round_calls += 1;
        match step {
            Form::F32 => Ok(v),
            Form::Half => {
                let src = fb.get_f32(v);
                let mut out = [0.0f32; 64];
                for i in 0..fb.n_lanes {
                    out[i] = round_half_like(src[i]);
                }
                Ok(fb.push_f32(out))
            }
        }
    }
}

// Actual `gather_bits` and `tile_mad` uniform path extracted from the patch.
include!(env!("MATRIX_EXPRESSIONS"));

fn row_of(lane: usize) -> usize {
    let m = lane & 31;
    ((m >> 1) & 3) | ((m >> 4) << 2)
}

fn col_of(lane: usize) -> usize {
    let m = lane & 31;
    ((m >> 3) & 1) * 4 + (m & 1) * 2
}

fn build_matrices(seed: i32) -> ([[f32; 8]; 8], [[f32; 8]; 8], [[f32; 8]; 8]) {
    // Non-symmetric signed values with wide dynamic range so FMA ordering and rounding
    // differences (e.g. reversed `k` loop or omitted `narrow::round`) produce distinct bits.
    let mut a = [[0.0f32; 8]; 8];
    let mut b = [[0.0f32; 8]; 8];
    let mut c = [[0.0f32; 8]; 8];
    for r in 0..8 {
        for col in 0..8 {
            let ri = r as i32;
            let ci = col as i32;
            let scale = if (r + col) % 3 == 0 { 1.0 / 3.0 } else { 1.0 / 7.0 };
            a[r][col] = (((ri * 13 + ci * 7 + seed + 3) % 29) - 14) as f32 * scale;
            b[r][col] = (((ri * 11 + ci * 5 + seed + 1) % 31) - 15) as f32 * (1.0 / 5.0);
            c[r][col] = (((ri * 3 + ci * 17 + seed + 2) % 23) - 11) as f32 * (1.0 / 11.0);
        }
    }
    (a, b, c)
}

#[test]
fn uniform_8x8_and_4x4_direct_and_cluster32_bit_exact() {
    for (n_lanes, cluster) in [(32usize, false), (64usize, true)] {
        let mats = [build_matrices(0), build_matrices(100)];
        for dim in [4u32, 8u32] {
            for step in [Form::F32, Form::Half] {
                let mut fb = FunctionBuilder::new(n_lanes);
                let mut a_in = [[0.0f32; 64]; 2];
                let mut b_in = [[0.0f32; 64]; 2];
                let mut c_in = [[0.0f32; 64]; 2];
                for lane in 0..n_lanes {
                    let (a, b, c) = &mats[lane / 32];
                    let r = row_of(lane);
                    let col = col_of(lane);
                    for j in 0..2 {
                        a_in[j][lane] = a[r][col + j];
                        b_in[j][lane] = b[r][col + j];
                        c_in[j][lane] = c[r][col + j];
                    }
                }
                let av = [fb.push_f32(a_in[0]), fb.push_f32(a_in[1])];
                let bv = [fb.push_f32(b_in[0]), fb.push_f32(b_in[1])];
                let cv = [fb.push_f32(c_in[0]), fb.push_f32(c_in[1])];
                let ln = Lane { emu: None, cluster };
                let how = TileMad {
                    dim,
                    step,
                    divergent: false,
                };
                let out = tile_mad_patched(&mut fb, &ln, &how, av, bv, cv).expect("tile_mad");
                assert!(!fb.fallback_taken);

                let expected_shuffles = if dim == 4 { 8 } else { 20 };
                assert_eq!(fb.shuffles.len(), expected_shuffles, "dim={dim}");
                for &(op, cmask) in &fb.shuffles {
                    assert_eq!(op, ShuffleOp::Xor);
                    let m = cmask.expect("ShuffleXor mask must be a compile-time constant");
                    assert!(m.is_power_of_two() && m < 32, "invalid mask {m}");
                }
                assert_eq!(fb.round_calls, 2 * dim as usize);

                let got = [fb.get_f32(out[0]), fb.get_f32(out[1])];
                for lane in 0..n_lanes {
                    let (a, b, c) = &mats[lane / 32];
                    let r = row_of(lane);
                    let col = col_of(lane);
                    let q_row = if dim == 4 { r & 4 } else { 0 };
                    let q_col = if dim == 4 { col & 4 } else { 0 };
                    for j in 0..2 {
                        let mut expected = c[r][col + j];
                        for k_step in 0..dim as usize {
                            expected = a[r][q_col + k_step].mul_add(b[q_row + k_step][col + j], expected);
                            if step == Form::Half {
                                expected = narrow::round_half_like(expected);
                            }
                        }
                        assert_eq!(
                            got[j][lane].to_bits(),
                            expected.to_bits(),
                            "mismatch n_lanes={n_lanes} dim={dim} step={step:?} lane={lane} j={j}"
                        );
                    }
                }
            }
        }
    }
}

#[test]
fn divergent_and_emulated_fall_through_without_shuffle_xor() {
    for (emu, divergent) in [(None, true), (Some(()), false), (Some(()), true)] {
        for dim in [4u32, 8u32] {
            let mut fb = FunctionBuilder::new(32);
            let z = fb.push_f32([0.0; 64]);
            let ln = Lane {
                emu,
                cluster: false,
            };
            let how = TileMad {
                dim,
                step: Form::F32,
                divergent,
            };
            let _ = tile_mad_patched(&mut fb, &ln, &how, [z, z], [z, z], [z, z]).expect("fallback");
            assert!(fb.fallback_taken, "emu={emu:?} divergent={divergent} dim={dim}");
            assert!(fb.shuffles.is_empty(), "must not emit ShuffleXor on fallback");
        }
    }
}
