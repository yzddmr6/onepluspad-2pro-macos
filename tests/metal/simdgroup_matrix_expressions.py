# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Extract the actual patched gather_bits and tile_mad uniform branch into the Rust host test."""
from pathlib import Path
import re
import sys


def post_image(patch_text: str, target_rel: str) -> str:
    for sec in re.split(r"(?=^diff --git )", patch_text, flags=re.M):
        if f" b/{target_rel}\n" in sec:
            return "\n".join(
                line[1:]
                for line in sec.splitlines()
                if line.startswith(("+", " "))
                and not line.startswith(("+++ ",))
            )
    raise ValueError(f"patch does not touch {target_rel}")


def block(src: str, prefix: str) -> str:
    at = src.index(prefix)
    depth = 0
    for pos in range(src.index("{", at), len(src)):
        depth += (src[pos] == "{") - (src[pos] == "}")
        if depth == 0:
            return src[at : pos + 1]
    raise ValueError(prefix)


patch = Path(sys.argv[1]).read_text()
matrix_post = post_image(patch, "crates/metal2vulkan/src/lower/simd/matrix.rs")
gather_fn = block(matrix_post, "fn gather_bits(")
fast_path = block(matrix_post, "if ln.emu.is_none() && !divergent")

print(gather_fn)
print(
    """
fn tile_mad_patched(
    fb: &mut FunctionBuilder<'_>,
    ln: &Lane,
    how: &TileMad,
    a: [SValue; 2],
    b: [SValue; 2],
    mut acc: [SValue; 2],
) -> BResult<[SValue; 2]> {
    let TileMad {
        dim,
        step,
        divergent,
    } = *how;
    let own = ln.metal(fb)?;
"""
)
print(fast_path)
print(
    """
    fb.fallback_taken = true;
    Ok(acc)
}
"""
)
