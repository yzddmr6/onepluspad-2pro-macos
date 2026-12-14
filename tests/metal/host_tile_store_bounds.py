# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Extract the production tile-store and room-bound functions from the runtime patch for host testing."""
from pathlib import Path
import sys


def patch_post_by_file(patch_text: str) -> dict[str, str]:
    files: dict[str, list[str]] = {}
    current = None
    for line in patch_text.splitlines():
        if line.startswith("diff --git "):
            parts = line.split()
            current = parts[3][2:] if len(parts) >= 4 and parts[3].startswith("b/") else None
            if current is not None:
                files.setdefault(current, [])
            continue
        if current is None or line.startswith(("+++ ", "--- ", "@@ ", "index ", "new file", "deleted file")):
            continue
        if line.startswith((" ", "+")):
            files[current].append(line[1:])
    return {path: "\n".join(lines) for path, lines in files.items()}


def extract_fn(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for pos in range(brace, len(source)):
        ch = source[pos]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return source[start : pos + 1]
    raise ValueError(f"unterminated function {signature!r}")


def main() -> None:
    patch_path = Path(sys.argv[1])
    by_file = patch_post_by_file(patch_path.read_text())

    dma_buf = by_file["crates/metal2vulkan-runtime/src/dma_buf.rs"]
    linear_plan = by_file["crates/metal2vulkan-runtime/src/linear_plan.rs"]
    in_place_image = by_file["crates/metal2vulkan-runtime/src/texture/in_place_image.rs"]
    texture = by_file["crates/metal2vulkan-runtime/src/texture.rs"]

    extracted = [
        extract_fn(dma_buf, "pub(crate) fn dma_buf_size_from_texels("),
        extract_fn(linear_plan, "pub(crate) fn tile_store_fits("),
        extract_fn(in_place_image, "pub(crate) fn writes_in_place("),
        extract_fn(in_place_image, "fn guard_host_tile_store("),
        extract_fn(in_place_image, "pub(crate) fn host_tile_store_refusal("),
        extract_fn(in_place_image, "pub(crate) fn host_in_place_room("),
        extract_fn(texture, "pub(crate) fn device_holds_for_policy("),
    ]
    code = "\n\n".join(extracted)
    code = code.replace("pub(crate) fn ", "fn ").replace("pub(super) fn ", "fn ")
    print(code)


if __name__ == "__main__":
    main()
