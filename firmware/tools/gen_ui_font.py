#!/usr/bin/env python3
"""Generates core/src/font_ui_data.cpp: 4-bit anti-aliased proportional UI fonts.

Glyphs come from Plus Jakarta Sans v2.7.1 (SIL OFL 1.1, Copyright 2020 The Plus
Jakarta Sans Project Authors, https://github.com/tokotype/PlusJakartaSans/releases/tag/2.7.1,
no Reserved Font Name). License text: LICENSES/Plus-Jakarta-Sans-OFL.txt.

Five optical sizes are generated:
  - Sm        (14 px Medium)   : captions, hints, small screens (scale 1)
  - Md        (18 px Regular)  : body copy, settings, dashboard, cards (scale 2)
  - Lg        (24 px SemiBold) : headlines, hero titles, choice buttons
  - DisplaySm (40 px Light)    : tabular clock/widget/battery numerals (small panels)
  - DisplayLg (64 px Light)    : tabular clock/widget/battery numerals (large panels)

Each glyph stores its tight bounding box (x_off, y_off, w, h, x_adv) and its
4-bit alpha coverage (0..15) compressed with a tiny byte-oriented RLE stream:
  0x00..0x3F : run of (b + 1) transparent pixels (alpha = 0)
  0x40..0x7F : run of (b - 0x40 + 1) opaque pixels (alpha = 15)
  0x80..0xBF : (b - 0x80 + 1) literal 4-bit pixels packed 2 per byte (high nibble first)

Usage:
  python3 firmware/tools/gen_ui_font.py <dir with PlusJakartaSans-*.ttf>

Uses macOS CoreText (via swift) when available, otherwise Pillow (ImageFont).
"""
from __future__ import annotations

import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

OUT = Path(__file__).resolve().parent.parent / "core" / "src" / "font_ui_data.cpp"

TEXT_CODEPOINTS: list[int] = (
    list(range(0x20, 0x7F))
    + list(range(0xA0, 0x100))
    + [0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026, 0x20AC]
)

DISPLAY_CODEPOINTS: list[int] = sorted(
    set(ord(c) for c in " 0123456789:%.+-/°CF")
)

SPECS = [
    # (name, ttf filename, pixel size, line_height, ascent, codepoints, tabular_digits)
    ("Sm",        "PlusJakartaSans-Medium.ttf",   13, 17, 11, TEXT_CODEPOINTS,    False),
    ("Md",        "PlusJakartaSans-Regular.ttf",  17, 22, 14, TEXT_CODEPOINTS,    False),
    ("Lg",        "PlusJakartaSans-SemiBold.ttf", 22, 28, 18, TEXT_CODEPOINTS,    False),
    ("DisplaySm", "PlusJakartaSans-Light.ttf",    38, 42, 32, DISPLAY_CODEPOINTS, True),
    ("DisplayLg", "PlusJakartaSans-Light.ttf",    58, 62, 49, DISPLAY_CODEPOINTS, True),
]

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
    let alpha4: [Int]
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
            // CoreGraphics origin is bottom-left; draw baseline at (baseX, boxH - baseY)
            var pos = CGPoint(x: Double(baseX) + xShift, y: Double(boxH - baseY))
            CTFontDrawGlyphs(font, &g, &pos, 1, ctx)
        }
    }

    // Quantize 8-bit grayscale -> 4-bit (0..15) with mild gamma lift for dark OLED readability
    var a4 = [Int](repeating: 0, count: boxW * boxH)
    var minX = boxW, minY = boxH, maxX = -1, maxY = -1
    for y in 0..<boxH {
        for x in 0..<boxW {
            let v = Double(buf[y * boxW + x]) / 255.0
            // Slight gamma correction (0.88) keeps thin light strokes crisp on RGB565 dark panels
            let lifted = v > 0 ? pow(v, 0.88) : 0.0
            let q = min(15, max(0, Int(round(lifted * 15.0))))
            a4[y * boxW + x] = q
            if q > 0 {
                if x < minX { minX = x }
                if x > maxX { maxX = x }
                if y < minY { minY = y }
                if y > maxY { maxY = y }
            }
        }
    }

    if maxX < minX {
        results.append(GlyphOut(cp: cp, x_off: 0, y_off: 0, w: 0, h: 0, x_adv: adv, alpha4: []))
    } else {
        let w = maxX - minX + 1
        let h = maxY - minY + 1
        var cropped: [Int] = []
        cropped.reserveCapacity(w * h)
        for y in minY...maxY {
            for x in minX...maxX {
                cropped.append(a4[y * boxW + x])
            }
        }
        // Top-down offset from glyph top (baseline is at y = req.ascent)
        let xOff = minX - baseX
        let yOff = req.ascent + (minY - baseY)
        results.append(GlyphOut(cp: cp, x_off: xOff, y_off: yOff, w: w, h: h, x_adv: adv, alpha4: cropped))
    }
}

let enc = JSONEncoder()
let outData = try enc.encode(results)
try outData.write(to: URL(fileURLWithPath: CommandLine.arguments[2]))
'''


def encode_rle(pixels: list[int]) -> bytes:
    """Encode 4-bit alpha values (0..15) using byte-oriented transparent/opaque/literal RLE."""
    out = bytearray()
    n = len(pixels)
    i = 0
    while i < n:
        # Check for run of 0s (transparent) or 15s (opaque) of length >= 2 (or 1 when optimal)
        v = pixels[i]
        if v == 0 or v == 15:
            j = i
            while j < n and pixels[j] == v and (j - i) < 64:
                j += 1
            run = j - i
            if run >= 2 or (run == 1 and (i + 1 == n or pixels[i + 1] in (0, 15))):
                out.append((run - 1) if v == 0 else (0x40 + run - 1))
                i = j
                continue
        # Otherwise accumulate literal pixels until a run of >= 3 identical 0s or 15s (or 64 literals)
        lits: list[int] = []
        while i < n and len(lits) < 64:
            if pixels[i] in (0, 15):
                j = i
                while j < n and pixels[j] == pixels[i] and (j - i) < 4:
                    j += 1
                if j - i >= 3:
                    break
            lits.append(pixels[i])
            i += 1
        out.append(0x80 + len(lits) - 1)
        for k in range(0, len(lits), 2):
            hi = lits[k] & 0xF
            lo = (lits[k + 1] & 0xF) if k + 1 < len(lits) else 0
            out.append((hi << 4) | lo)
    return bytes(out)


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
        "// 4-bit anti-aliased proportional UI fonts rasterized from Plus Jakarta Sans v2.7.1",
        "// (SIL OFL 1.1, Copyright 2020 The Plus Jakarta Sans Project Authors;",
        "// https://github.com/tokotype/PlusJakartaSans/releases/tag/2.7.1).",
        "// License text: LICENSES/Plus-Jakarta-Sans-OFL.txt.",
        '#include "hg/font_ui.hpp"',
        "",
        "namespace hg::ui_font {",
        "",
    ]

    grand_total = 0
    for name, filename, size, line_h, ascent, cps, tabular in SPECS:
        ttf = font_dir / filename
        if not ttf.exists():
            raise FileNotFoundError(f"missing {ttf}")
        glyphs = rasterize_swift(ttf, size, ascent, cps, tabular)
        glyphs.sort(key=lambda g: g["cp"])

        blob = bytearray()
        entries = []
        for g in glyphs:
            off = len(blob)
            assert off <= 0xFFFF, f"{name} RLE blob exceeds uint16_t ({off})"
            rle = encode_rle(g["alpha4"]) if g["w"] > 0 and g["h"] > 0 else b""
            blob.extend(rle)
            entries.append((g["cp"], off, g["w"], g["h"], g["x_off"], g["y_off"], g["x_adv"]))

        face_bytes = len(blob) + len(entries) * 10
        grand_total += face_bytes
        print(f"  {name:10s} ({size:2d}px, {len(entries):3d} glyphs): {len(blob):5d} B rle + {len(entries)*10:4d} B index = {face_bytes/1024:5.1f} KB")

        parts.append(f"static const uint8_t kData{name}[] = {{")
        parts.append(fmt_bytes(bytes(blob)))
        parts.append("};")
        parts.append("")
        parts.append(f"static const Glyph kGlyphs{name}[] = {{")
        for cp, off, w, h, xo, yo, xa in entries:
            parts.append(f"    {{0x{cp:04X}, {off}u, {w}, {h}, {xo}, {yo}, {xa}}},")
        parts.append("};")
        parts.append("")
        parts.append(
            f"const Face kFace{name} = {{{line_h}, {ascent}, {len(entries)}, kGlyphs{name}, kData{name}}};"
        )
        parts.append("")

    parts.append("}  // namespace hg::ui_font")
    parts.append("")

    OUT.write_text("\n".join(parts), encoding="utf-8")
    print(f"Wrote {OUT} — total ROM footprint: {grand_total/1024:.1f} KB ({grand_total} bytes)")


if __name__ == "__main__":
    main()
