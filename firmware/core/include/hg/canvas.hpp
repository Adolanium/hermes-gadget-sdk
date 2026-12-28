// Drawing primitives over an RGB565 framebuffer.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "hg/font_ui.hpp"

namespace hg {

constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

// Fast overflow-free RGB565 alpha blend (`alpha` in 0..255; 0 = bg, 255 = fg).
inline uint16_t rgb565_blend(uint16_t bg, uint16_t fg, uint8_t alpha) {
  if (alpha == 0 || bg == fg) return bg;
  if (alpha == 255) return fg;
  const uint32_t a = (static_cast<uint32_t>(alpha) * 32u + 127u) / 255u;
  const uint32_t b = (bg | (static_cast<uint32_t>(bg) << 16)) & 0x07E0F81Fu;
  const uint32_t f = (fg | (static_cast<uint32_t>(fg) << 16)) & 0x07E0F81Fu;
  const uint32_t res = ((b * (32u - a) + f * a + 0x02008010u) >> 5) & 0x07E0F81Fu;
  return static_cast<uint16_t>(res | (res >> 16));
}

class Canvas {
 public:
  // `stride` is the framebuffer's row length in pixels when this canvas is a
  // view into a wider framebuffer (0 = `width`).
  //
  // Rows [base_y, base_y + rows) are the ones the framebuffer actually holds;
  // drawing outside them is dropped. This is how a board with room for only a
  // band of the panel keeps one coordinate space for the whole screen: it
  // points `pixels` at the band and sets `base_y` to the first row in it.
  // `base_y` 0 and `rows` 0 mean the framebuffer holds every row of `height`.
  Canvas(uint16_t* pixels, int width, int height, bool swap_bytes, int stride = 0, int base_y = 0, int rows = 0)
      : px_(pixels), w_(width), h_(height), stride_(stride > 0 ? stride : width), swap_(swap_bytes),
        base_y_(base_y), rows_(rows > 0 ? rows : height) {}

  int width() const { return w_; }
  int height() const { return h_; }

  // Restricts drawing to rows [y0, y1); everything outside is left untouched.
  void set_clip_rows(int y0, int y1);
  void reset_clip() { set_clip_rows(0, h_); }
  int clip_y0() const { return clip_y0_; }
  int clip_y1() const { return clip_y1_; }

  void pixel(int x, int y, uint16_t color);
  // Alpha-blends `color` over the existing framebuffer pixel (`alpha` 0..255).
  void blend_pixel(int x, int y, uint16_t color, uint8_t alpha);
  void fill_rect(int x, int y, int w, int h, uint16_t color);
  void rect(int x, int y, int w, int h, uint16_t color);
  // Anti-aliased filled rounded rectangle, and 1 px anti-aliased rounded outline.
  void fill_round_rect(int x, int y, int w, int h, int r, uint16_t color);
  void round_rect(int x, int y, int w, int h, int r, uint16_t color);
  void fill_circle(int cx, int cy, int r, uint16_t color);
  void ring(int cx, int cy, int r, int thickness, uint16_t color);
  // The part of a ring facing right (dir > 0) or left (dir < 0), about +-55 degrees.
  void arc(int cx, int cy, int r, int thickness, int dir, uint16_t color);
  // 1-bit bitmap (row-major, MSB first, rows padded to bytes): set bits are
  // drawn in `color`, clear bits are left untouched.
  void bitmap1(int x, int y, int w, int h, const uint8_t* bits, uint16_t color);

  // Monospace 5x7 / 12x12 CJK text at an integer scale; returns x after last glyph.
  int text(int x, int y, std::string_view s, int scale, uint16_t color);
  static int text_width(std::string_view s, int scale);
  static int line_height(int scale);

  // Proportional 4-bit anti-aliased UI text (Plus Jakarta Sans with CJK/5x7 fallback).
  int text_ui(int x, int y, std::string_view s, UiFont font, uint16_t color);
  static int text_ui_width(std::string_view s, UiFont font);
  static int line_height_ui(UiFont font);

  // Copies a w*h RGB565 block (native byte order) into the framebuffer.
  void blit(int x, int y, int w, int h, const uint16_t* src);
  // Draws the src_px*src_px RGB565 picture `src` (native byte order) as a size*size square, by
  // nearest pixel. 0x0000 is transparent: those pixels are left untouched. Its rows band_y to
  // band_y + band_rows - 1 come from `band`, band_rows rows of src_px pixels, instead.
  void picture(int x, int y, int size, const uint16_t* src, int src_px, const uint16_t* band, int band_y,
               int band_rows);

 private:
  uint16_t encode(uint16_t c) const { return swap_ ? static_cast<uint16_t>((c >> 8) | (c << 8)) : c; }
  // The framebuffer rows this canvas can write: the clip rows clipped to the
  // rows the buffer holds. `true` when the window is empty.
  bool row_window(int& y0, int& y1) const {
    y0 = std::max(clip_y0_, base_y_);
    y1 = std::min(std::min(clip_y1_, h_), base_y_ + rows_);
    return y0 >= y1;
  }

  uint16_t* px_;
  int w_, h_, stride_;
  bool swap_;
  int base_y_, rows_;
  int clip_y0_ = 0;
  int clip_y1_ = 1 << 30;
};

// Greedy word wrap to `max_chars` columns. Honours '\n'; breaks words longer
// than a line.
std::vector<std::string> wrap_text(std::string_view text, int max_chars);

// Pixel-accurate greedy word wrap and ellipsis truncation for proportional UI text.
std::vector<std::string> wrap_text_ui(std::string_view text, int max_px, UiFont font);
std::string fit_ui(std::string_view s, int max_px, UiFont font);

}  // namespace hg
