#!/usr/bin/env python3
"""Generates core/src/font_ui_data.cpp: 2-bit anti-aliased proportional UI fonts.

Glyphs come from Plus Jakarta Sans v2.7.1 (SIL OFL 1.1, Copyright 2020 The Plus
Jakarta Sans Project Authors, https://github.com/tokotype/PlusJakartaSans/releases/tag/2.7.1,
no Reserved Font Name). License text: LICENSES/Plus-Jakarta-Sans-OFL.txt.

Five optical sizes are generated:
  - Sm        (13 px Medium)   : captions, hints, small screens
  - Md        (17 px Regular)  : body copy, settings, dashboard, cards
  - Lg        (22 px SemiBold) : headlines, hero titles, choice buttons
  - DisplaySm (38 px Light)    : tabular clock/widget/battery numerals (small panels)
  - DisplayLg (58 px Light)    : tabular clock/widget/battery numerals (large panels)

Each glyph stores a 5-byte inline header (w, h, x_off, y_off, x_adv) followed by
a compact row-repeated, left-predicted 2-bit alpha bitstream (4 levels: 0, 85,
170, 255). For each row y > 0, a single '0' bit repeats row y - 1 verbatim; a
'1' bit precedes a coded row where each pixel predicts from its left neighbour
(starting at 0) via kNext[prev][k]:
  k = 0 -> '0'    (1 bit)
  k = 1 -> '10'   (2 bits)
  k = 2 -> '110'  (3 bits)
  k = 3 -> '111'  (3 bits)

Usage:
  python3 firmware/tools/gen_ui_font.py <dir with PlusJakartaSans-*.ttf>
"""
from __future__ import annotations

import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

OUT = Path(__file__).resolve().parent.parent / "core" / "src" / "font_ui_data.cpp"

# ASCII 0x20..0x7E + ES/DE accents + common typographic punctuation (123 glyphs).
# Rare Latin-1 code points outside this set fall back cleanly to font::glyph().
TEXT_CODEPOINTS: list[int] = sorted(
    set(range(0x20, 0x7F))
    | set(ord(c) for c in "¡¿°ÁÉÍÓÚÑÜÄÖßáéíóúñüäö–—‘’“”•…€")
)

DISPLAY_CODEPOINTS: list[int] = sorted(
    set(ord(c) for c in " 0123456789:%.+-/°")
)

SPECS = [
    # (name, ttf filename, pixel size, line_height, ascent, codepoints, tabular_digits, has_ascii_table)
    ("Sm",        "PlusJakartaSans-Medium.ttf",   13, 17, 11, TEXT_CODEPOINTS,    False, True),
    ("Md",        "PlusJakartaSans-Regular.ttf",  17, 22, 14, TEXT_CODEPOINTS,    False, True),
    ("Lg",        "PlusJakartaSans-SemiBold.ttf", 22, 28, 18, TEXT_CODEPOINTS,    False, True),
    ("DisplaySm", "PlusJakartaSans-Light.ttf",    38, 42, 32, DISPLAY_CODEPOINTS, True,  False),
    ("DisplayLg", "PlusJakartaSans-Light.ttf",    58, 62, 49, DISPLAY_CODEPOINTS, True,  False),
]

# Left-context transition table matching Canvas::text_ui() in core/src/canvas.cpp.
K_NEXT = (
    (0, 3, 1, 2),
    (0, 3, 2, 1),
    (3, 0, 1, 2),
    (3, 0, 1, 2),
)

SWIFT_RASTERIZER = r'''
import CoreGraphics
import CoreText
import Foundation

struct Req: Codable {
    let ttf: String
    let size: Double
    let ascent: Int
    let codepoints: [Int]
    let tabular: Bool
}

struct GlyphOut: Codable {
    let cp: Int
    let x_off: Int
    let y_off: Int
    let w: Int
    let h: Int
    let x_adv: Int
    let alpha2: [Int]
}

let reqData = try Data(contentsOf: URL(fileURLWithPath: CommandLine.arguments[1]))
let req = try JSONDecoder().decode(Req.self, from: reqData)

let url = URL(fileURLWithPath: req.ttf) as CFURL
guard let descs = CTFontManagerCreateFontDescriptorsFromURL(url) as? [CTFontDescriptor],
      let desc = descs.first else {
    fputs("Failed to load font: \(req.ttf)\n", stderr)
    exit(1)
}
let font = CTFontCreateWithFontDescriptor(desc, CGFloat(req.size), nil)

let boxW = max(32, Int(ceil(req.size * 1.8)))
let boxH = max(32, Int(ceil(req.size * 1.8)))
let baseX = Int(ceil(req.size * 0.35))
let baseY = Int(ceil(req.size * 1.25)) // bottom-up baseline in CGContext

let cs = CGColorSpaceCreateDeviceGray()

// Measure max digit advance for tabular numerals
var digitAdv = 0
if req.tabular {
    for d in 0x30...0x39 {
        var uni = UniChar(d)
        var g: CGGlyph = 0
        if CTFontGetGlyphsForCharacters(font, &uni, &g, 1) {
            var adv = CGSize.zero
            CTFontGetAdvancesForGlyphs(font, .horizontal, &g, &adv, 1)
            digitAdv = max(digitAdv, Int(round(adv.width)))
        }
    }
}

var results: [GlyphOut] = []
for cp in req.codepoints {
    var uni = UniChar(cp)
    var glyph: CGGlyph = 0
    let ok = CTFontGetGlyphsForCharacters(font, &uni, &glyph, 1)
    var advSize = CGSize.zero
    if ok {
        CTFontGetAdvancesForGlyphs(font, .horizontal, &glyph, &advSize, 1)
    }
    var adv = max(1, Int(round(advSize.width)))
    var xShift: Double = 0.0
    if req.tabular && cp >= 0x30 && cp <= 0x39 && digitAdv > 0 {
        xShift = Double(digitAdv - adv) / 2.0
        adv = digitAdv
    }

    var buf = [UInt8](repeating: 0, count: boxW * boxH)
    if ok && cp != 0x20 && cp != 0xA0 {
        buf.withUnsafeMutableBytes { ptr in
            let ctx = CGContext(
                data: ptr.baseAddress,
                width: boxW,
                height: boxH,
                bitsPerComponent: 8,
                bytesPerRow: boxW,
                space: cs,
                bitmapInfo: CGImageAlphaInfo.none.rawValue
            )!
            ctx.setAllowsAntialiasing(true)
            ctx.setShouldAntialias(true)
            ctx.setShouldSmoothFonts(false)
            ctx.setFillColor(gray: 0.0, alpha: 1.0)
            ctx.fill(CGRect(x: 0, y: 0, width: boxW, height: boxH))
            ctx.setFillColor(gray: 1.0, alpha: 1.0)
            var g = glyph
            var pos = CGPoint(x: Double(baseX) + xShift, y: Double(boxH - baseY))
            CTFontDrawGlyphs(font, &g, &pos, 1, ctx)
        }
    }

    // Quantize 8-bit grayscale -> 2-bit (0..3) with mild gamma lift for dark OLED readability
    var a2 = [Int](repeating: 0, count: boxW * boxH)
    var minX = boxW, minY = boxH, maxX = -1, maxY = -1
    for y in 0..<boxH {
        for x in 0..<boxW {
            let v = Double(buf[y * boxW + x]) / 255.0
            let lifted = v > 0 ? pow(v, 0.88) : 0.0
            let q = min(3, max(0, Int(round(lifted * 3.0))))
            a2[y * boxW + x] = q
            if q > 0 {
                if x < minX { minX = x }
                if x > maxX { maxX = x }
                if y < minY { minY = y }
                if y > maxY { maxY = y }
            }
        }
    }

    if maxX < minX {
        results.append(GlyphOut(cp: cp, x_off: 0, y_off: 0, w: 0, h: 0, x_adv: adv, alpha2: []))
    } else {
        let w = maxX - minX + 1
        let h = maxY - minY + 1
        var cropped: [Int] = []
        cropped.reserveCapacity(w * h)
        for y in minY...maxY {
            for x in minX...maxX {
                cropped.append(a2[y * boxW + x])
            }
        }
        let xOff = minX - baseX
        let yOff = req.ascent + (minY - baseY)
        results.append(GlyphOut(cp: cp, x_off: xOff, y_off: yOff, w: w, h: h, x_adv: adv, alpha2: cropped))
    }
}

let enc = JSONEncoder()
let outData = try enc.encode(results)
try outData.write(to: URL(fileURLWithPath: CommandLine.arguments[2]))
'''


def encode_bits(pixels: list[int], w: int, h: int) -> bytes:
    """Encode a w*h grid of 2-bit alpha values (0..3) into row-repeat left-predicted bits."""
    bits: list[int] = []
    prev_row: list[int] | None = None
    for y in range(h):
        row = pixels[y * w : (y + 1) * w]
        if prev_row is not None and row == prev_row:
            bits.append(0)
            continue
        if prev_row is not None:
            bits.append(1)
        prev = 0
        for px in row:
            k = K_NEXT[prev].index(px)
            if k == 0:
                bits.append(0)
            elif k == 1:
                bits.extend((1, 0))
            elif k == 2:
                bits.extend((1, 1, 0))
            else:
                bits.extend((1, 1, 1))
            prev = px
        prev_row = row

    out = bytearray((len(bits) + 7) // 8)
    for i, b in enumerate(bits):
        if b:
            out[i >> 3] |= 1 << (7 - (i & 7))
    return bytes(out)


def decode_bits(data: bytes, w: int, h: int) -> list[int]:
    """Reference decoder matching Canvas::text_ui() bit-for-bit."""
    def read_bit(pos: list[int]) -> int:
        p = pos[0]
        pos[0] = p + 1
        return (data[p >> 3] >> (7 - (p & 7))) & 1

    def decode_row(pos: list[int]) -> list[int]:
        row = []
        prev = 0
        for _ in range(w):
            if not read_bit(pos):
                k = 0
            elif not read_bit(pos):
                k = 1
            else:
                k = 2 + read_bit(pos)
            prev = K_NEXT[prev][k]
            row.append(prev)
        return row

    out: list[int] = []
    pos = [0]
    prev_row_pos = 0
    for y in range(h):
        if y > 0 and not read_bit(pos):
            rp = [prev_row_pos]
            out.extend(decode_row(rp))
        else:
            prev_row_pos = pos[0]
            out.extend(decode_row(pos))
    return out


def rasterize_swift(ttf: Path, size: int, ascent: int, codepoints: list[int], tabular: bool) -> list[dict]:
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        src = tmp / "rast.swift"
        req = tmp / "req.json"
        out = tmp / "out.json"
        src.write_text(SWIFT_RASTERIZER, encoding="utf-8")
        req.write_text(
            json.dumps({"ttf": str(ttf), "size": size, "ascent": ascent, "codepoints": codepoints, "tabular": tabular}),
            encoding="utf-8",
        )
        subprocess.run(["swift", str(src), str(req), str(out)], check=True)
        return json.loads(out.read_text(encoding="utf-8"))


def fmt_bytes(data: bytes, indent: str = "    ") -> str:
    lines = []
    for i in range(0, len(data), 16):
        chunk = data[i : i + 16]
        lines.append(indent + ", ".join(f"0x{b:02X}" for b in chunk) + ",")
    return "\n".join(lines)


def fmt_u16(vals: list[int], indent: str = "    ") -> str:
    lines = []
    for i in range(0, len(vals), 12):
        chunk = vals[i : i + 12]
        lines.append(indent + ", ".join(f"{v}u" for v in chunk) + ",")
    return "\n".join(lines)


def main() -> None:
    if len(sys.argv) < 2:
        print("usage: gen_ui_font.py <dir with PlusJakartaSans-*.ttf>", file=sys.stderr)
        sys.exit(2)
    font_dir = Path(sys.argv[1])
    if not shutil.which("swift"):
        print("gen_ui_font.py currently requires macOS swift/CoreText", file=sys.stderr)
        sys.exit(1)

    parts = [
        "// Generated by firmware/tools/gen_ui_font.py — do not edit by hand.",
        "//",
        "// 2-bit anti-aliased proportional UI fonts rasterized from Plus Jakarta Sans v2.7.1",
        "// (SIL OFL 1.1, Copyright 2020 The Plus Jakarta Sans Project Authors;",
        "// https://github.com/tokotype/PlusJakartaSans/releases/tag/2.7.1).",
        "// License text: LICENSES/Plus-Jakarta-Sans-OFL.txt.",
        '#include "hg/font_ui.hpp"',
        "",
        "namespace hg::ui_font {",
        "",
    ]

    grand_total = 0
    for name, filename, size, line_h, ascent, cps, tabular, has_ascii in SPECS:
        ttf = font_dir / filename
        if not ttf.exists():
            raise FileNotFoundError(f"missing {ttf}")
        glyphs = rasterize_swift(ttf, size, ascent, cps, tabular)
        glyphs.sort(key=lambda g: g["cp"])

        blob = bytearray()
        ascii_off: list[int] = [0] * 95
        extras: list[tuple[int, int]] = []
        for g in glyphs:
            off = len(blob)
            assert off <= 0xFFFF, f"{name} data blob exceeds uint16_t ({off})"
            w, h = g["w"], g["h"]
            xo, yo, xa = g["x_off"], g["y_off"], g["x_adv"]
            assert 0 <= w <= 255 and 0 <= h <= 255
            assert -128 <= xo <= 127 and -128 <= yo <= 127 and 0 <= xa <= 255
            blob.extend((w, h, xo & 0xFF, yo & 0xFF, xa))
            if w > 0 and h > 0:
                encoded = encode_bits(g["alpha2"], w, h)
                assert decode_bits(encoded, w, h) == g["alpha2"], f"round-trip mismatch for {name} U+{g['cp']:04X}"
                blob.extend(encoded)
            cp = g["cp"]
            if has_ascii and 0x20 <= cp <= 0x7E:
                ascii_off[cp - 0x20] = off
            else:
                extras.append((cp, off))

        index_bytes = (len(ascii_off) * 2 if has_ascii else 0) + len(extras) * 4
        face_bytes = len(blob) + index_bytes
        grand_total += face_bytes
        print(
            f"  {name:10s} ({size:2d}px, {len(glyphs):3d} glyphs): "
            f"{len(blob):5d} B blob + {index_bytes:3d} B index = {face_bytes/1024:4.1f} KB"
        )

        parts.append(f"static const uint8_t kData{name}[] = {{")
        parts.append(fmt_bytes(bytes(blob)))
        parts.append("};")
        parts.append("")
        if has_ascii:
            parts.append(f"static const uint16_t kAscii{name}[95] = {{")
            parts.append(fmt_u16(ascii_off))
            parts.append("};")
            parts.append("")
        parts.append(f"static const Extra kExtra{name}[] = {{")
        for cp, off in extras:
            parts.append(f"    {{0x{cp:04X}, {off}u}},")
        parts.append("};")
        parts.append("")
        ascii_ptr = f"kAscii{name}" if has_ascii else "nullptr"
        parts.append(
            f"const Face kFace{name} = {{{line_h}, {ascent}, {len(extras)}, {ascii_ptr}, kExtra{name}, kData{name}}};"
        )
        parts.append("")

    parts.append("}  // namespace hg::ui_font")
    parts.append("")

    OUT.write_text("\n".join(parts), encoding="utf-8")
    print(f"Wrote {OUT} — total ROM footprint: {grand_total/1024:.1f} KB ({grand_total} bytes)")


if __name__ == "__main__":
    main()
