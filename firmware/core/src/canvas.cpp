#include "hg/canvas.hpp"

#include <algorithm>

#include "hg/font.hpp"
#include "hg/font_cjk.hpp"

namespace hg {

namespace {

// Pure integer floor(sqrt(v)) without pulling double-precision libm sqrt on MCUs; 0 for v <= 0.
int isqrt_px(int64_t v) {
  if (v <= 0) return 0;
  uint64_t n = static_cast<uint64_t>(v);
  uint64_t res = 0;
  uint64_t bit = uint64_t{1} << 62;
  while (bit > n) bit >>= 2;
  while (bit) {
    if (n >= res + bit) {
      n -= res + bit;
      res = (res >> 1) + bit;
    } else {
      res >>= 1;
    }
    bit >>= 2;
  }
  return static_cast<int>(res);
}

// Sub-pixel alpha coverage (0..255) for a circle of radius `r` at integer offset (dx, dy)
// using fixed-point 16x sub-pixel radial distance: smooth 1 px AA fringe.
uint8_t circle_cov(int dx, int dy, int r) {
  const int64_t d2 = static_cast<int64_t>(dx) * dx + static_cast<int64_t>(dy) * dy;
  const int64_t r_in = std::max(0, r - 1);
  if (d2 <= r_in * r_in) return 255;
  const int64_t r_out = r + 1;
  if (d2 >= r_out * r_out) return 0;
  const int dist16 = isqrt_px(d2 * 256);
  const int edge = r * 16 + 8 - dist16;  // 16 at r-0.5, 0 at r+0.5
  if (edge <= 0) return 0;
  if (edge >= 16) return 255;
  return static_cast<uint8_t>(edge * 255 / 16);
}

uint8_t ring_cov(int dx, int dy, int r, int inner) {
  const uint8_t out_a = circle_cov(dx, dy, r);
  if (out_a == 0) return 0;
  const uint8_t in_a = inner > 0 ? circle_cov(dx, dy, inner) : 0;
  return out_a > in_a ? static_cast<uint8_t>(out_a - in_a) : 0;
}

int fallback_scale(const ui_font::Face& face) {
  return face.line_height >= 24 ? 2 : 1;
}

int glyph_advance(const ui_font::Face& face, char32_t cp) {
  ui_font::Glyph g;
  if (ui_font::find(face, cp, g)) return g.x_adv;
  const int fs = fallback_scale(face);
  if (font::columns(cp) == 2) return font::kCjkSize * fs + fs;
  if (font::drawable(cp)) return font::kCellWidth * fs;
  if (ui_font::find(face, '?', g)) return g.x_adv;
  return font::kCellWidth * fs;
}

void draw_ring_arc(Canvas& c, int cx, int cy, int r, int thickness, int dir, uint16_t color) {
  if (r <= 0 || thickness <= 0) return;
  const int inner = std::max(0, r - thickness);
  for (int dy = -r; dy <= r; ++dy) {
    const int y = cy + dy;
    if (y < c.clip_y0() || y >= c.clip_y1() || y < 0 || y >= c.height()) continue;
    const int ady = dy < 0 ? -dy : dy;
    for (int dx = -r; dx <= r; ++dx) {
      if (dir && dir * dx * 10 < ady * 7) continue;  // outside the +-55 degree cone
      const uint8_t a = ring_cov(dx, dy, r, inner);
      if (a > 0) c.blend_pixel(cx + dx, y, color, a);
    }
  }
}

void draw_cjk_glyph(Canvas& c, int x, int y, const uint8_t* bits, int scale, uint16_t color) {
  for (int bit = 0; bit < font::kCjkSize * font::kCjkSize; ++bit) {
    if ((bits[bit >> 3] >> (7 - (bit & 7))) & 1) {
      c.fill_rect(x + (bit % font::kCjkSize) * scale, y + (bit / font::kCjkSize) * scale, scale, scale, color);
    }
  }
}

void draw_mono_glyph(Canvas& c, int x, int y, const uint8_t* rows, int scale, uint16_t color) {
  for (int row = 0; row < font::kGlyphHeight; ++row) {
    const uint8_t bits = rows[row];
    for (int col = 0; col < font::kGlyphWidth; ++col) {
      if ((bits >> (font::kGlyphWidth - 1 - col)) & 1) {
        c.fill_rect(x + col * scale, y + row * scale, scale, scale, color);
      }
    }
  }
}

// Left-context 2-bit alpha transition table matching firmware/tools/gen_ui_font.py.
constexpr uint8_t kUiNext[4][4] = {
    {0, 3, 1, 2},
    {0, 3, 2, 1},
    {3, 0, 1, 2},
    {3, 0, 1, 2},
};

uint8_t read_bit(const uint8_t* bits, uint32_t& pos) {
  const uint8_t b = (bits[pos >> 3] >> (7 - (pos & 7))) & 1u;
  ++pos;
  return b;
}

void decode_ui_row(Canvas& c, const uint8_t* bits, uint32_t& pos, int gx, int py, int w, bool draw, uint16_t color) {
  uint8_t prev = 0;
  for (int col = 0; col < w; ++col) {
    uint8_t k = 0;
    if (read_bit(bits, pos)) {
      if (!read_bit(bits, pos)) k = 1;
      else k = static_cast<uint8_t>(2 + read_bit(bits, pos));
    }
    prev = kUiNext[prev][k];
    if (draw && prev) c.blend_pixel(gx + col, py, color, static_cast<uint8_t>(prev * 85));
  }
}

}  // namespace

uint16_t rgb565_blend(uint16_t bg, uint16_t fg, uint8_t alpha) {
  if (alpha == 0 || bg == fg) return bg;
  if (alpha == 255) return fg;
  const uint32_t a = (static_cast<uint32_t>(alpha) * 32u + 127u) / 255u;
  const uint32_t b = (bg | (static_cast<uint32_t>(bg) << 16)) & 0x07E0F81Fu;
  const uint32_t f = (fg | (static_cast<uint32_t>(fg) << 16)) & 0x07E0F81Fu;
  const uint32_t res = ((b * (32u - a) + f * a + 0x02008010u) >> 5) & 0x07E0F81Fu;
  return static_cast<uint16_t>(res | (res >> 16));
}

void Canvas::set_clip_rows(int y0, int y1) {
  clip_y0_ = std::max(0, y0);
  clip_y1_ = std::min(h_, y1);
}

void Canvas::pixel(int x, int y, uint16_t color) {
  if (x < 0 || x >= w_ || y < clip_y0_ || y >= clip_y1_ || y >= h_) return;
  if (y < base_y_ || y >= base_y_ + rows_) return;
  px_[(y - base_y_) * stride_ + x] = encode(color);
}

void Canvas::blend_pixel(int x, int y, uint16_t color, uint8_t alpha) {
  if (alpha == 0) return;
  if (x < 0 || x >= w_ || y < clip_y0_ || y >= clip_y1_ || y >= h_) return;
  if (y < base_y_ || y >= base_y_ + rows_) return;
  uint16_t& slot = px_[(y - base_y_) * stride_ + x];
  if (alpha == 255) {
    slot = encode(color);
    return;
  }
  const uint16_t bg = encode(slot);  // encode() is self-inverse byte swap
  slot = encode(rgb565_blend(bg, color, alpha));
}

void Canvas::fill_rect(int x, int y, int w, int h, uint16_t color) {
  int x0 = std::max(0, x), x1 = std::min(w_, x + w);
  int y0 = std::max(clip_y0_, y), y1 = std::min(std::min(h_, clip_y1_), y + h);
  y0 = std::max(y0, base_y_);
  y1 = std::min(y1, base_y_ + rows_);
  if (x0 >= x1 || y0 >= y1) return;
  uint16_t c = encode(color);
  for (int yy = y0; yy < y1; ++yy) {
    std::fill(px_ + (yy - base_y_) * stride_ + x0, px_ + (yy - base_y_) * stride_ + x1, c);
  }
}

void Canvas::rect(int x, int y, int w, int h, uint16_t color) {
  fill_rect(x, y, w, 1, color);
  fill_rect(x, y + h - 1, w, 1, color);
  fill_rect(x, y, 1, h, color);
  fill_rect(x + w - 1, y, 1, h, color);
}

void Canvas::fill_round_rect(int x, int y, int w, int h, int r, uint16_t color) {
  if (w <= 0 || h <= 0) return;
  r = std::min(r, std::min(w, h) / 2);
  if (r <= 1) {
    fill_rect(x, y, w, h, color);
    return;
  }
  fill_rect(x, y + r, w, h - 2 * r, color);
  const int cr = r - 1;
  for (int i = 0; i < r; ++i) {
    const int dy = cr - i, y_top = y + i, y_bot = y + h - 1 - i;
    int solid_in = r;
    for (int j = 0; j < r; ++j) {
      const uint8_t a = circle_cov(cr - j, dy, cr);
      if (a == 255) {
        solid_in = j;
        break;
      }
      if (a > 0) {
        blend_pixel(x + j, y_top, color, a);
        blend_pixel(x + w - 1 - j, y_top, color, a);
        blend_pixel(x + j, y_bot, color, a);
        blend_pixel(x + w - 1 - j, y_bot, color, a);
      }
    }
    if (w > 2 * solid_in) {
      fill_rect(x + solid_in, y_top, w - 2 * solid_in, 1, color);
      fill_rect(x + solid_in, y_bot, w - 2 * solid_in, 1, color);
    }
  }
}

void Canvas::round_rect(int x, int y, int w, int h, int r, uint16_t color) {
  if (w <= 0 || h <= 0) return;
  r = std::min(r, std::min(w, h) / 2);
  if (r <= 1) {
    rect(x, y, w, h, color);
    return;
  }
  fill_rect(x + r, y, w - 2 * r, 1, color);
  fill_rect(x + r, y + h - 1, w - 2 * r, 1, color);
  fill_rect(x, y + r, 1, h - 2 * r, color);
  fill_rect(x + w - 1, y + r, 1, h - 2 * r, color);
  const int cr = r - 1;
  for (int i = 0; i < r; ++i) {
    const int dy = cr - i, y_top = y + i, y_bot = y + h - 1 - i;
    for (int j = 0; j < r; ++j) {
      const uint8_t a = ring_cov(cr - j, dy, cr, cr - 1);
      if (a > 0) {
        blend_pixel(x + j, y_top, color, a);
        blend_pixel(x + w - 1 - j, y_top, color, a);
        blend_pixel(x + j, y_bot, color, a);
        blend_pixel(x + w - 1 - j, y_bot, color, a);
      }
    }
  }
}

void Canvas::fill_circle(int cx, int cy, int r, uint16_t color) {
  if (r <= 0) {
    pixel(cx, cy, color);
    return;
  }
  int win0 = 0, win1 = 0;
  if (row_window(win0, win1)) return;
  const int y0 = std::max(win0, cy - r), y1 = std::min(win1 - 1, cy + r);
  const int r_in = std::max(0, r - 1);
  for (int y = y0; y <= y1; ++y) {
    const int dy = y - cy;
    int dx_solid = -1;
    const int64_t rem = static_cast<int64_t>(r_in) * r_in - static_cast<int64_t>(dy) * dy;
    if (rem >= 0) {
      dx_solid = isqrt_px(rem);
      fill_rect(cx - dx_solid, y, 2 * dx_solid + 1, 1, color);
    }
    for (int dx = dx_solid + 1; dx <= r; ++dx) {
      const uint8_t a = circle_cov(dx, dy, r);
      if (a == 0) break;
      blend_pixel(cx + dx, y, color, a);
      if (dx > 0) blend_pixel(cx - dx, y, color, a);
    }
  }
}

void Canvas::ring(int cx, int cy, int r, int thickness, uint16_t color) {
  draw_ring_arc(*this, cx, cy, r, thickness, 0, color);
}

void Canvas::arc(int cx, int cy, int r, int thickness, int dir, uint16_t color) {
  draw_ring_arc(*this, cx, cy, r, thickness, dir, color);
}

void Canvas::bitmap1(int x, int y, int w, int h, const uint8_t* bits, uint16_t color) {
  const int stride = (w + 7) / 8;
  const uint16_t c = encode(color);
  int y0, y1;
  if (row_window(y0, y1)) return;
  y0 = std::max(y0, y);
  y1 = std::min(y1, y + h);
  for (int yy = y0; yy < y1; ++yy) {
    const uint8_t* row = bits + (yy - y) * stride;
    for (int col = 0; col < w; ++col) {
      int xx = x + col;
      if (xx < 0 || xx >= w_) continue;
      if ((row[col >> 3] >> (7 - (col & 7))) & 1) px_[(yy - base_y_) * stride_ + xx] = c;
    }
  }
}

int Canvas::text(int x, int y, std::string_view s, int scale, uint16_t color) {
  if (scale < 1) scale = 1;
  for (size_t i = 0; i < s.size();) {
    const char32_t cp = font::next(s, i);
    if (font::columns(cp) == 2) {
      if (const uint8_t* g = font::cjk_glyph(cp)) {
        draw_cjk_glyph(*this, x, y, g, scale, color);
      } else {
        text(x + 3 * scale, y, "?", scale, color);
      }
      x += 2 * font::kCellWidth * scale;
      continue;
    }
    draw_mono_glyph(*this, x, y + font::kAsciiYOffset * scale, font::glyph_rows(cp), scale, color);
    x += font::kCellWidth * scale;
  }
  return x;
}

int Canvas::text_width(std::string_view s, int scale) {
  if (s.empty()) return 0;
  return static_cast<int>(font::length(s)) * font::kCellWidth * scale - scale;
}

int Canvas::line_height(int scale) { return font::kCellHeight * scale; }

int Canvas::text_ui(int x, int y, std::string_view s, UiFont f, uint16_t color) {
  const ui_font::Face& face = ui_font::face(f);
  const int fs = fallback_scale(face);
  int win0 = 0, win1 = 0;
  const bool empty_win = row_window(win0, win1);
  for (size_t i = 0; i < s.size();) {
    const char32_t cp = font::next(s, i);
    ui_font::Glyph g;
    if (!ui_font::find(face, cp, g)) {
      if (font::columns(cp) == 2) {
        if (!empty_win) {
          if (const uint8_t* cjk = font::cjk_glyph(cp)) {
            const int gy = y + std::max(0, (static_cast<int>(face.line_height) - font::kCjkSize * fs) / 2);
            draw_cjk_glyph(*this, x, gy, cjk, fs, color);
          } else {
            text_ui(x + 2, y, "?", f, color);
          }
        }
        x += font::kCjkSize * fs + fs;
        continue;
      }
      if (font::drawable(cp)) {
        if (!empty_win) {
          const int gy = y + std::max(0, static_cast<int>(face.ascent) - font::kGlyphHeight * fs);
          draw_mono_glyph(*this, x, gy, font::glyph_rows(cp), fs, color);
        }
        x += font::kCellWidth * fs;
        continue;
      }
      if (!ui_font::find(face, '?', g)) {
        x += font::kCellWidth * fs;
        continue;
      }
    }

    if (!empty_win && g.w > 0 && g.h > 0) {
      const int gx = x + g.x_off;
      const int gy = y + g.y_off;
      if (gy + g.h > win0 && gy < win1 && gx + g.w > 0 && gx < w_) {
        uint32_t pos = 0, prev_row = 0;
        for (int row = 0; row < g.h; ++row) {
          const int py = gy + row;
          if (py >= win1) break;
          const bool draw = py >= win0;
          if (row > 0 && !read_bit(g.bits, pos)) {
            if (draw) {
              uint32_t rp = prev_row;
              decode_ui_row(*this, g.bits, rp, gx, py, g.w, true, color);
            }
          } else {
            prev_row = pos;
            decode_ui_row(*this, g.bits, pos, gx, py, g.w, draw, color);
          }
        }
      }
    }
    x += g.x_adv;
  }
  return x;
}

int Canvas::text_ui_width(std::string_view s, UiFont f) {
  if (s.empty()) return 0;
  const ui_font::Face& face = ui_font::face(f);
  int w = 0;
  for (size_t i = 0; i < s.size();) w += glyph_advance(face, font::next(s, i));
  return w;
}

int Canvas::line_height_ui(UiFont f) { return ui_font::face(f).line_height; }

void Canvas::blit(int x, int y, int w, int h, const uint16_t* src) {
  for (int row = 0; row < h; ++row) {
    int yy = y + row;
    if (yy < clip_y0_ || yy >= clip_y1_ || yy >= h_ || yy < 0) continue;
    if (yy < base_y_ || yy >= base_y_ + rows_) continue;
    for (int col = 0; col < w; ++col) {
      int xx = x + col;
      if (xx < 0 || xx >= w_) continue;
      px_[(yy - base_y_) * stride_ + xx] = encode(src[row * w + col]);
    }
  }
}

void Canvas::picture(int x, int y, int size, const uint16_t* src, int src_px, const uint16_t* band, int band_y,
                     int band_rows) {
  for (int row = 0; row < size; ++row) {
    int yy = y + row;
    if (yy < clip_y0_ || yy >= clip_y1_ || yy >= h_ || yy < 0) continue;
    if (yy < base_y_ || yy >= base_y_ + rows_) continue;
    const int src_row = row * src_px / size, in_band = src_row - band_y;
    const uint16_t* line = in_band >= 0 && in_band < band_rows ? band + in_band * src_px : src + src_row * src_px;
    for (int col = 0; col < size; ++col) {
      int xx = x + col;
      uint16_t c = line[col * src_px / size];
      if (xx < 0 || xx >= w_ || !c) continue;
      px_[(yy - base_y_) * stride_ + xx] = encode(c);
    }
  }
}

namespace {

struct Unit {
  std::string_view text;
  bool space_before;
};

std::vector<Unit> split_units(std::string_view para) {
  std::vector<Unit> units;
  bool space = false;
  size_t i = 0;
  while (i < para.size()) {
    if (para[i] == ' ') {
      space = true;
      ++i;
      continue;
    }
    const size_t start = i;
    size_t j = i;
    if (font::columns(font::next(para, j)) == 2) {
      units.push_back({para.substr(start, j - start), space});
      i = j;
    } else {
      while (i < para.size() && para[i] != ' ') {
        size_t k = i;
        if (font::columns(font::next(para, k)) == 2) break;
        i = k;
      }
      units.push_back({para.substr(start, i - start), space});
    }
    space = false;
  }
  return units;
}

int measure_cp(const ui_font::Face* face, char32_t cp) {
  return face ? glyph_advance(*face, cp) : static_cast<int>(font::columns(cp));
}

int measure_str(const ui_font::Face* face, std::string_view s) {
  int w = 0;
  for (size_t i = 0; i < s.size();) w += measure_cp(face, font::next(s, i));
  return w;
}

// Unified paragraph word-wrapper: measures in display columns when `face == nullptr`,
// or in proportional pixels for `*face`.
std::vector<std::string> wrap_impl(std::string_view text, int max_w, const ui_font::Face* face) {
  std::vector<std::string> lines;
  if (max_w <= 0) return lines;
  const int space_w = face ? glyph_advance(*face, ' ') : 1;
  size_t i = 0;
  while (i <= text.size()) {
    const size_t nl = text.find('\n', i);
    const std::string_view para = text.substr(i, nl == std::string_view::npos ? std::string_view::npos : nl - i);
    std::string line;
    int line_w = 0;
    for (const Unit& u : split_units(para)) {
      std::string_view word = u.text;
      int word_w = measure_str(face, word);
      while (word_w > max_w && !word.empty()) {
        if (!line.empty()) {
          lines.push_back(std::move(line));
          line.clear();
          line_w = 0;
        }
        size_t pos = 0;
        int acc = 0;
        while (pos < word.size()) {
          size_t next = pos;
          const int gw = measure_cp(face, font::next(word, next));
          if (pos > 0 && acc + gw > max_w) break;
          acc += gw;
          pos = next;
        }
        lines.emplace_back(word.substr(0, pos));
        word.remove_prefix(pos);
        word_w = measure_str(face, word);
      }
      if (word.empty()) continue;
      const int gap = (!line.empty() && u.space_before) ? space_w : 0;
      if (line_w + gap + word_w > max_w && !line.empty()) {
        lines.push_back(std::move(line));
        line.clear();
        line_w = 0;
      } else if (gap) {
        line.push_back(' ');
        line_w += space_w;
      }
      line.append(word);
      line_w += word_w;
    }
    lines.push_back(std::move(line));
    if (nl == std::string_view::npos) break;
    i = nl + 1;
  }
  while (!lines.empty() && lines.back().empty()) lines.pop_back();
  return lines;
}

}  // namespace

std::vector<std::string> wrap_text(std::string_view text, int max_chars) {
  return wrap_impl(text, max_chars < 1 ? 1 : max_chars, nullptr);
}

std::string fit_ui(std::string_view s, int max_px, UiFont f) {
  if (max_px <= 0 || s.empty()) return {};
  if (Canvas::text_ui_width(s, f) <= max_px) return std::string(s);
  const ui_font::Face& face = ui_font::face(f);
  const int ell_w = Canvas::text_ui_width("..", f);
  const bool with_ell = max_px > ell_w;
  const int budget = with_ell ? max_px - ell_w : max_px;
  size_t i = 0;
  int w = 0;
  while (i < s.size()) {
    size_t next = i;
    const int gw = glyph_advance(face, font::next(s, next));
    if (w + gw > budget) break;
    w += gw;
    i = next;
  }
  std::string out(s.substr(0, i));
  if (with_ell) out += "..";
  return out;
}

std::vector<std::string> wrap_text_ui(std::string_view text, int max_px, UiFont f) {
  return wrap_impl(text, max_px, &ui_font::face(f));
}

}  // namespace hg
