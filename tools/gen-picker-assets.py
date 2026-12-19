#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Deterministically generate firmware/boot-manager/generated/PickerAssets.h.

Produces a single isolated generated header containing:
  - 16x16 supersampled rounded-corner 2-bit alpha mask,
  - Original procedural geometric OS (144x144) and utility (36x36) icons,
  - Bilingual EN/ZH UI and BootHandoff.h safety notice strings,
  - Minimal OFL-1.1 Noto Sans CJK SC bitmap glyph subset (44 px),
all compressed with single-byte 2-bit RLE: byte = ((run_len - 1) << 2) | alpha2.
"""
import argparse
import hashlib
import math
from pathlib import Path
import sys
from PIL import Image, ImageDraw, ImageFont

REPO = Path(__file__).resolve().parents[1]
OUT_FILE = REPO / "firmware/boot-manager/generated/PickerAssets.h"
DEFAULT_FONT = Path("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc")
CJK_TTC_INDEX = 2  # Simplified Chinese (SC) face in NotoSansCJK-Regular.ttc
OS_ICON_SIZE = 144
UTIL_ICON_SIZE = 36
CORNER_RADIUS = 16
FONT_PX = 44
SUPERSAMPLE = 4

UI_STRINGS = [
    ("PICKER_STR_SELECT_OS", "Select an operating system", "选择要启动的系统"),
    ("PICKER_STR_BOOT_PRE", "Booting ", ""),
    ("PICKER_STR_BOOT_MID", " in ", " 秒后启动 "),
    ("PICKER_STR_BOOT_SUF", " s", ""),
    ("PICKER_STR_RECOV_PRE", "Entering recovery in ", ""),
    ("PICKER_STR_RECOV_SUF", " s", " 秒后进入恢复模式"),
    (
        "PICKER_STR_HINT_TIMER",
        "Vol +/- : Select   Power : Confirm   Tap : Select/Boot",
        "音量+/-：选择   电源键：确认   触控：点击选择/启动",
    ),
    (
        "PICKER_STR_HINT_PAUSED",
        "Vol +/- : Select   Power : Confirm   Idle : %u s",
        "音量+/-：选择   电源键：确认   无操作 %u 秒恢复",
    ),
    (
        "PICKER_STR_HINT_NO_INPUT",
        "No input device: default entry boots when timer ends",
        "未检测到输入设备：倒计时结束后将启动默认系统",
    ),
    ("PICKER_STR_ACT_RESET", "Restart", "重启"),
    ("PICKER_STR_ACT_SHUTDOWN", "Power off", "关机"),
    ("PICKER_STR_ACT_FASTBOOT", "Fastboot", "Fastboot"),
    ("PICKER_STR_LANG_LABEL", "中文", "EN"),
    ("PICKER_STR_CANCEL", "Cancel", "取消"),
]

# Exact BootHandoff.h English notice strings -> Simplified Chinese translations.
NOTICE_MAP = [
    ("One-shot request could not be cleared", "一次性启动请求清除失败，已暂停自动启动"),
    ("Requested system is not installed", "请求启动的系统未安装"),
    ("macOS failed twice in a row; automatic boot paused", "macOS 连续启动失败两次，已暂停自动启动"),
    ("Linux failed twice in a row; automatic boot paused", "Linux 连续启动失败两次，已暂停自动启动"),
    ("Boot failed twice in a row; automatic boot paused", "系统连续启动失败两次，已暂停自动启动"),
    ("BOOT.BIN failed twice; loading previous BOOT.BIN", "BOOT.BIN 连续失败两次，正在回退上一版本 BOOT.BIN"),
    ("Fastboot request failed", "Fastboot 请求失败"),
]


def rle_encode_alpha2(img: Image.Image) -> bytes:
    """Encode an L-mode image as 2-bit RLE: ((run_len - 1) << 2) | alpha2 (run 1..64)."""
    pixels = [(v + 42) // 85 for v in img.getdata()]
    out = bytearray()
    i = 0
    n = len(pixels)
    while i < n:
        a = pixels[i]
        run = 1
        while run < 64 and i + run < n and pixels[i + run] == a:
            run += 1
        out.append(((run - 1) << 2) | a)
        i += run
    return bytes(out)


def fmt_hex_bytes(data: bytes, per_line: int = 24) -> list[str]:
    lines = []
    for off in range(0, len(data), per_line):
        chunk = data[off : off + per_line]
        lines.append("  " + ", ".join(f"0x{b:02X}" for b in chunk) + ",")
    return lines


def c_u16_str(text: str) -> str:
    parts = []
    for ch in text:
        cp = ord(ch)
        if ch == "\\":
            parts.append("\\\\")
        elif ch == '"':
            parts.append('\\"')
        elif 0x20 <= cp <= 0x7E:
            parts.append(ch)
        else:
            parts.append(f"\\x{cp:04X}")
    return 'L"' + "".join(parts) + '"'


def render_corner_mask() -> list[list[int]]:
    """16x16 top-left quarter circle coverage (0..3) using 4x4 supersampling."""
    r = CORNER_RADIUS
    mask = []
    for y in range(r):
        row = []
        for x in range(r):
            hits = 0
            for sy in range(SUPERSAMPLE):
                dy = (r - 1) - (y + (sy + 0.5) / SUPERSAMPLE)
                for sx in range(SUPERSAMPLE):
                    dx = (r - 1) - (x + (sx + 0.5) / SUPERSAMPLE)
                    if dx * dx + dy * dy <= (r - 0.5) * (r - 0.5):
                        hits += 1
            row.append((hits * 3 + (SUPERSAMPLE * SUPERSAMPLE // 2)) // (SUPERSAMPLE * SUPERSAMPLE))
        mask.append(row)
    return mask


def _canvas(size: int) -> tuple[Image.Image, ImageDraw.ImageDraw, int]:
    s = size * SUPERSAMPLE
    img = Image.new("L", (s, s), 0)
    return img, ImageDraw.Draw(img), s


def _finish(img: Image.Image, size: int) -> Image.Image:
    return img.resize((size, size), Image.Resampling.BOX)


def draw_os_macos() -> Image.Image:
    """Original geometric desktop display + stand mark (no third-party logo)."""
    img, d, s = _canvas(OS_ICON_SIZE)
    u = s / 100.0
    d.rounded_rectangle([12 * u, 16 * u, 88 * u, 68 * u], radius=10 * u, fill=255)
    d.rounded_rectangle([20 * u, 24 * u, 80 * u, 59 * u], radius=5 * u, fill=0)
    d.rounded_rectangle([28 * u, 31 * u, 72 * u, 52 * u], radius=4 * u, fill=140)
    d.rectangle([44 * u, 68 * u, 56 * u, 79 * u], fill=255)
    d.rounded_rectangle([30 * u, 78 * u, 70 * u, 85 * u], radius=3.5 * u, fill=255)
    return _finish(img, OS_ICON_SIZE)


def draw_os_linux() -> Image.Image:
    """Original geometric 3-node orbit ring mark."""
    img, d, s = _canvas(OS_ICON_SIZE)
    cx = cy = s / 2.0
    u = s / 100.0
    d.ellipse([cx - 34 * u, cy - 34 * u, cx + 34 * u, cy + 34 * u], outline=255, width=int(round(9 * u)))
    for deg in (-90, 30, 150):
        rad = math.radians(deg)
        px = cx + 32 * u * math.cos(rad)
        py = cy + 32 * u * math.sin(rad)
        d.ellipse([px - 12 * u, py - 12 * u, px + 12 * u, py + 12 * u], fill=0)
        d.ellipse([px - 8.5 * u, py - 8.5 * u, px + 8.5 * u, py + 8.5 * u], fill=255)
    d.ellipse([cx - 9 * u, cy - 9 * u, cx + 9 * u, cy + 9 * u], fill=160)
    return _finish(img, OS_ICON_SIZE)


def draw_os_android() -> Image.Image:
    """Original geometric dome + twin dots + antennae mark."""
    img, d, s = _canvas(OS_ICON_SIZE)
    u = s / 100.0
    d.line([(33 * u, 33 * u), (24 * u, 18 * u)], fill=255, width=int(round(5.5 * u)))
    d.line([(67 * u, 33 * u), (76 * u, 18 * u)], fill=255, width=int(round(5.5 * u)))
    d.pieslice([16 * u, 28 * u, 84 * u, 96 * u], start=180, end=360, fill=255)
    d.rounded_rectangle([16 * u, 60 * u, 84 * u, 78 * u], radius=6 * u, fill=255)
    for ex in (36 * u, 64 * u):
        d.ellipse([ex - 5 * u, 46 * u, ex + 5 * u, 56 * u], fill=0)
    return _finish(img, OS_ICON_SIZE)


def draw_os_generic() -> Image.Image:
    """Original geometric layered diamond mark."""
    img, d, s = _canvas(OS_ICON_SIZE)
    u = s / 100.0
    d.polygon([(50 * u, 14 * u), (84 * u, 50 * u), (50 * u, 86 * u), (16 * u, 50 * u)], fill=255)
    d.polygon([(50 * u, 28 * u), (70 * u, 50 * u), (50 * u, 72 * u), (30 * u, 50 * u)], fill=0)
    d.polygon([(50 * u, 38 * u), (60 * u, 50 * u), (50 * u, 62 * u), (40 * u, 50 * u)], fill=170)
    return _finish(img, OS_ICON_SIZE)


def draw_util_reset() -> Image.Image:
    img, d, s = _canvas(UTIL_ICON_SIZE)
    u = s / 100.0
    d.arc([16 * u, 16 * u, 84 * u, 84 * u], start=35, end=315, fill=255, width=int(round(10 * u)))
    d.polygon([(78 * u, 14 * u), (84 * u, 38 * u), (60 * u, 32 * u)], fill=255)
    return _finish(img, UTIL_ICON_SIZE)


def draw_util_shutdown() -> Image.Image:
    img, d, s = _canvas(UTIL_ICON_SIZE)
    u = s / 100.0
    d.arc([16 * u, 20 * u, 84 * u, 88 * u], start=-50, end=230, fill=255, width=int(round(10 * u)))
    d.rounded_rectangle([45 * u, 10 * u, 55 * u, 50 * u], radius=4 * u, fill=255)
    return _finish(img, UTIL_ICON_SIZE)


def draw_util_fastboot() -> Image.Image:
    img, d, s = _canvas(UTIL_ICON_SIZE)
    u = s / 100.0
    d.polygon([(56 * u, 10 * u), (24 * u, 54 * u), (48 * u, 54 * u),
               (42 * u, 90 * u), (76 * u, 44 * u), (52 * u, 44 * u)], fill=255)
    return _finish(img, UTIL_ICON_SIZE)


def draw_util_lang() -> Image.Image:
    img, d, s = _canvas(UTIL_ICON_SIZE)
    u = s / 100.0
    w = int(round(8 * u))
    d.ellipse([14 * u, 14 * u, 86 * u, 86 * u], outline=255, width=w)
    d.ellipse([33 * u, 14 * u, 67 * u, 86 * u], outline=255, width=int(round(6.5 * u)))
    d.line([(16 * u, 50 * u), (84 * u, 50 * u)], fill=255, width=int(round(6.5 * u)))
    return _finish(img, UTIL_ICON_SIZE)


def collect_codepoints() -> list[int]:
    cps = set(range(0x20, 0x7F))
    for _, en, zh in UI_STRINGS:
        for ch in en + zh:
            cps.add(ord(ch))
    for en, zh in NOTICE_MAP:
        for ch in en + zh:
            cps.add(ord(ch))
    return sorted(cps)


def rasterize_font(font_path: Path, codepoints: list[int]) -> tuple[int, int, list[tuple[int, int, int, int, int, int, int]], bytes]:
    font = ImageFont.truetype(str(font_path), FONT_PX, index=CJK_TTC_INDEX)
    ascent, descent = font.getmetrics()
    line_h = ascent + descent
    meta = []
    blob = bytearray()
    for cp in codepoints:
        ch = chr(cp)
        adv = max(1, int(round(font.getlength(ch))))
        bbox = font.getbbox(ch, anchor="ls")
        if bbox is None or bbox[2] <= bbox[0] or bbox[3] <= bbox[1]:
            meta.append((cp, adv, 0, 0, 0, 0, len(blob)))
            continue
        x0, y0, x1, y1 = bbox
        gw, gh = x1 - x0, y1 - y0
        img = Image.new("L", (gw, gh), 0)
        ImageDraw.Draw(img).text((-x0, -y0), ch, font=font, fill=255, anchor="ls")
        off = len(blob)
        blob.extend(rle_encode_alpha2(img))
        dy = ascent + y0
        if not (0 <= adv <= 255 and 0 <= gw <= 255 and 0 <= gh <= 255 and -128 <= x0 <= 127 and -128 <= dy <= 127):
            raise ValueError(f"Glyph U+{cp:04X} metrics out of INT8/UINT8 range: {(adv, gw, gh, x0, dy)}")
        meta.append((cp, adv, gw, gh, x0, dy, off))
    return ascent, line_h, meta, bytes(blob)


def generate_header(font_path: Path) -> str:
    font_sha = hashlib.sha256(font_path.read_bytes()).hexdigest()
    corner = render_corner_mask()

    os_imgs = [draw_os_macos(), draw_os_linux(), draw_os_android(), draw_os_generic()]
    util_imgs = [draw_util_reset(), draw_util_shutdown(), draw_util_fastboot(), draw_util_lang()]

    icon_blob = bytearray()
    os_offs = []
    for im in os_imgs:
        os_offs.append(len(icon_blob))
        icon_blob.extend(rle_encode_alpha2(im))
    util_offs = []
    for im in util_imgs:
        util_offs.append(len(icon_blob))
        icon_blob.extend(rle_encode_alpha2(im))

    cps = collect_codepoints()
    ascent, line_h, glyphs, glyph_blob = rasterize_font(font_path, cps)

    out = [
        "/* SPDX-License-Identifier: BSD-2-Clause-Patent AND OFL-1.1 */",
        "/* Auto-generated by tools/gen-picker-assets.py -- DO NOT EDIT.",
        f" * Font: Noto Sans CJK SC Regular (SHA-256 {font_sha}), {FONT_PX} px, {len(glyphs)} glyphs.",
        " * Copyright 2014-2021 Adobe and Google Inc., licensed under SIL Open Font License 1.1.",
        " */",
        "#ifndef PICKER_ASSETS_H",
        "#define PICKER_ASSETS_H",
        "",
        "#ifndef PICKER_CHAR16",
        "#define PICKER_CHAR16 CHAR16",
        "#endif",
        "",
        f"#define PICKER_CORNER_R    {CORNER_RADIUS}U",
        f"#define PICKER_OS_ICON_PX  {OS_ICON_SIZE}U",
        f"#define PICKER_UT_ICON_PX  {UTIL_ICON_SIZE}U",
        f"#define PICKER_FONT_ASCENT {ascent}U",
        f"#define PICKER_FONT_HEIGHT {line_h}U",
        f"#define PICKER_GLYPH_COUNT {len(glyphs)}U",
        f"#define PICKER_NOTICE_COUNT {len(NOTICE_MAP)}U",
        "",
        "typedef enum {",
        "  PickerIconMacos = 0,",
        "  PickerIconLinux = 1,",
        "  PickerIconAndroid = 2,",
        "  PickerIconGeneric = 3",
        "} PICKER_OS_ICON;",
        "",
        "typedef enum {",
        "  PickerUIconReset = 0,",
        "  PickerUIconShutdown = 1,",
        "  PickerUIconFastboot = 2,",
        "  PickerUIconLang = 3",
        "} PICKER_UTIL_ICON;",
        "",
        "typedef enum {",
    ]
    for idx, (name, _, _) in enumerate(UI_STRINGS):
        out.append(f"  {name} = {idx},")
    out.extend([
        f"  PICKER_STR_COUNT = {len(UI_STRINGS)}",
        "} PICKER_STR_ID;",
        "",
        "typedef struct {",
        "  UINT16  Cp;",
        "  UINT8   Adv;",
        "  UINT8   W;",
        "  UINT8   H;",
        "  INT8    Dx;",
        "  INT8    Dy;",
        "  UINT32  Off;",
        "} PICKER_GLYPH;",
        "",
        "typedef struct {",
        "  CONST PICKER_CHAR16  *En;",
        "  CONST PICKER_CHAR16  *Zh;",
        "} PICKER_NOTICE_TR;",
        "",
        "STATIC CONST PICKER_CHAR16 * CONST gPickerStr[2][PICKER_STR_COUNT] = {",
        "  {",
    ])
    for _, en, _ in UI_STRINGS:
        out.append(f"    {c_u16_str(en)},")
    out.append("  }, {")
    for _, _, zh in UI_STRINGS:
        out.append(f"    {c_u16_str(zh)},")
    out.extend([
        "  }",
        "};",
        "",
        "STATIC CONST PICKER_NOTICE_TR gPickerNotices[PICKER_NOTICE_COUNT] = {",
    ])
    for en, zh in NOTICE_MAP:
        out.append(f"  {{ {c_u16_str(en)}, {c_u16_str(zh)} }},")
    out.extend([
        "};",
        "",
        f"STATIC CONST UINT8 gPickerCornerMask[{CORNER_RADIUS}][{CORNER_RADIUS}] = {{",
    ])
    for row in corner:
        out.append("  { " + ", ".join(f"{v:2d}" for v in row) + " },")
    out.extend([
        "};",
        "",
        "STATIC CONST UINT32 gPickerOsIconOff[4] = { " + ", ".join(str(x) for x in os_offs) + " };",
        "STATIC CONST UINT32 gPickerUtilIconOff[4] = { " + ", ".join(str(x) for x in util_offs) + " };",
        f"STATIC CONST UINT8 gPickerIconRle[{len(icon_blob)}] = {{",
    ])
    out.extend(fmt_hex_bytes(bytes(icon_blob), 24))
    out.extend([
        "};",
        "",
        f"STATIC CONST PICKER_GLYPH gPickerGlyphs[{len(glyphs)}] = {{",
    ])
    for i in range(0, len(glyphs), 2):
        pair = glyphs[i : i + 2]
        entries = [f"{{0x{cp:04X},{adv},{w},{h},{dx},{dy},{off}}}" for cp, adv, w, h, dx, dy, off in pair]
        out.append("  " + ", ".join(entries) + ",")
    out.extend([
        "};",
        "",
        f"STATIC CONST UINT8 gPickerGlyphRle[{len(glyph_blob)}] = {{",
    ])
    out.extend(fmt_hex_bytes(glyph_blob, 24))
    out.extend([
        "};",
        "",
        "#endif /* PICKER_ASSETS_H */",
        "",
    ])
    return "\n".join(out)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--font", type=Path, default=DEFAULT_FONT)
    parser.add_argument("--output", type=Path, default=OUT_FILE)
    parser.add_argument("--check", action="store_true", help="verify generated header matches output file")
    args = parser.parse_args()

    if not args.font.is_file():
        print(f"gen-picker-assets: font not found: {args.font}", file=sys.stderr)
        return 1

    try:
        disp = str(args.output.resolve().relative_to(REPO.resolve()))
    except ValueError:
        disp = str(args.output)

    text = generate_header(args.font)
    if args.check:
        if not args.output.is_file() or args.output.read_text(encoding="utf-8") != text:
            print(f"gen-picker-assets: {args.output} is out of date; re-run tools/gen-picker-assets.py", file=sys.stderr)
            return 1
        print(f"gen-picker-assets: {disp} OK ({len(text.splitlines())} lines)")
        return 0

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(text, encoding="utf-8")
    print(f"gen-picker-assets: wrote {disp} ({len(text.splitlines())} lines, {len(text)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
