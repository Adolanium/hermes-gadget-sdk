#include "hg/canvas.hpp"

#include <algorithm>
#include <cmath>

#include "hg/font.hpp"
#include "hg/font_cjk.hpp"

namespace hg {

namespace {

// Integer square root (floor(sqrt(v))); 0 for v <= 0.
int isqrt_px(int64_t v) {
  if (v <= 0) return 0;
  int64_t r = static_cast<int64_t>(std::sqrt(static_cast<double>(v)));
  while ((r + 1) * (r + 1) <= v) ++r;
  while (r * r > v) --r;
  return static_cast<int>(r);
}

// Sub-pixel alpha coverage (0..255) for a circle of radius `r` at integer offset (dx, dy)
// using fixed-point 16x sub-pixel radial distance: smooth 1 px AA fringe.
uint8_t circle_cov(int dx, int dy, int r) {
  const int64_t d2 = static_cast<int64_t>(dx) * dx + static_cast<int64_t>(dy) * dy;
  const int64_t r_in = std::max(0, r - 1);
  if (d2 <= r_in * r_in) return 255;
  const int64_t r_out = r + 1;
  if (d2 >= r_out * r_out) return 0;
  // dist16 = sqrt(d2 * 256) in 1/16 px; full inside <= (r - 0.5)*16, zero past (r + 0.5)*16.
  const int dist16 = isqrt_px(d2 * 256);
  const int edge = r * 16 + 8 - dist16;  // 16 at r-0.5, 0 at r+0.5
  if (edge <= 0) return 0;
  if (edge >= 16) return 255;
  return static_cast<uint8_t>(edge * 255 / 16);
}

int fallback_scale(const ui_font::Face& face) {
  return face.line_height >= 24 ? 2 : 1;
}

int glyph_advance(const ui_font::Face& face, char32_t cp) {
  if (const ui_font::Glyph* g = ui_font::find(face, cp)) return g->x_adv;
  const int fs = fallback_scale(face);
  if (font::columns(cp) == 2) return font::kCjkSize * fs + fs;
  if (font::drawable(cp)) return font::kCellWidth * fs;
  if (const ui_font::Glyph* q = ui_font::find(face, '?')) return q->x_adv;
  return font::kCellWidth * fs;
}

}  // namespace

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
  // Centre horizontal slab is 100% solid.
  fill_rect(x, y + r, w, h - 2 * r, color);
  // Top and bottom bands: solid centre span plus smoothly anti-aliased corner arcs.
  const int cr = r - 1;
  for (int i = 0; i < r; ++i) {
    const int dy = cr - i;  // distance from corner circle centre
    const int y_top = y + i;
    const int y_bot = y + h - 1 - i;
    int solid_in = r;
    for (int j = 0; j < r; ++j) {
      const int dx = cr - j;
      const uint8_t a = circle_cov(dx, dy, cr);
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
  // Straight edges between the corner arcs.
  fill_rect(x + r, y, w - 2 * r, 1, color);
  fill_rect(x + r, y + h - 1, w - 2 * r, 1, color);
  fill_rect(x, y + r, 1, h - 2 * r, color);
  fill_rect(x + w - 1, y + r, 1, h - 2 * r, color);
  // 1 px anti-aliased quarter-circle corners.
  const int cr = r - 1;
  for (int i = 0; i < r; ++i) {
    const int dy = cr - i;
    const int y_top = y + i;
    const int y_bot = y + h - 1 - i;
    for (int j = 0; j < r; ++j) {
      const int dx = cr - j;
      const uint8_t out_a = circle_cov(dx, dy, cr);
      const uint8_t in_a = cr > 0 ? circle_cov(dx, dy, cr - 1) : 0;
      const uint8_t a = out_a > in_a ? static_cast<uint8_t>(out_a - in_a) : 0;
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
  for (int dy = -r; dy <= r; ++dy) {
    const int y = cy + dy;
    if (y < clip_y0_ || y >= clip_y1_ || y < base_y_ || y >= base_y_ + rows_ || y < 0 || y >= h_) continue;
    // Fast solid horizontal interior scanline, AA edge pixels on each side.
    int dx_solid = -1;
    const int r_in = std::max(0, r - 1);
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
  if (r <= 0 || thickness <= 0) return;
  const int inner = std::max(0, r - thickness);
  for (int dy = -r; dy <= r; ++dy) {
    const int y = cy + dy;
    if (y < clip_y0_ || y >= clip_y1_ || y < base_y_ || y >= base_y_ + rows_ || y < 0 || y >= h_) continue;
    for (int dx = -r; dx <= r; ++dx) {
      const uint8_t out_a = circle_cov(dx, dy, r);
      if (out_a == 0) continue;
      const uint8_t in_a = inner > 0 ? circle_cov(dx, dy, inner) : 0;
      const uint8_t a = out_a > in_a ? static_cast<uint8_t>(out_a - in_a) : 0;
      if (a > 0) blend_pixel(cx + dx, y, color, a);
    }
  }
}

void Canvas::arc(int cx, int cy, int r, int thickness, int dir, uint16_t color) {
  if (r <= 0 || thickness <= 0) return;
  const int inner = std::max(0, r - thickness);
  for (int dy = -r; dy <= r; ++dy) {
    const int y = cy + dy;
    if (y < clip_y0_ || y >= clip_y1_ || y < base_y_ || y >= base_y_ + rows_ || y < 0 || y >= h_) continue;
    const int ady = dy < 0 ? -dy : dy;
    for (int dx = -r; dx <= r; ++dx) {
      if (dir * dx * 10 < ady * 7) continue;  // outside the +-55 degree cone
      const uint8_t out_a = circle_cov(dx, dy, r);
      if (out_a == 0) continue;
      const uint8_t in_a = inner > 0 ? circle_cov(dx, dy, inner) : 0;
      const uint8_t a = out_a > in_a ? static_cast<uint8_t>(out_a - in_a) : 0;
      if (a > 0) blend_pixel(cx + dx, y, color, a);
    }
  }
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
      // Wide characters are 12x12, filling the whole line pitch.
      if (const uint8_t* g = font::cjk_glyph(cp)) {
        for (int bit = 0; bit < font::kCjkSize * font::kCjkSize; ++bit) {
          if ((g[bit >> 3] >> (7 - (bit & 7))) & 1) {
            fill_rect(x + (bit % font::kCjkSize) * scale, y + (bit / font::kCjkSize) * scale, scale, scale, color);
          }
        }
      } else {
        text(x + 3 * scale, y, "?", scale, color);  // no glyph: a '?' centred in the two columns
      }
      x += 2 * font::kCellWidth * scale;
      continue;
    }
    const char* g = font::glyph(cp);
    const int y0 = y + font::kAsciiYOffset * scale;
    for (int row = 0; row < font::kGlyphHeight; ++row) {
      for (int col = 0; col < font::kGlyphWidth; ++col) {
        if (g[row * font::kGlyphWidth + col] == '#') {
          fill_rect(x + col * scale, y0 + row * scale, scale, scale, color);
        }
      }
    }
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
    const ui_font::Glyph* g = ui_font::find(face, cp);
    if (!g) {
      if (font::columns(cp) == 2) {
        if (!empty_win) {
          if (const uint8_t* cjk = font::cjk_glyph(cp)) {
            const int gy = y + std::max(0, (static_cast<int>(face.line_height) - font::kCjkSize * fs) / 2);
            for (int bit = 0; bit < font::kCjkSize * font::kCjkSize; ++bit) {
              if ((cjk[bit >> 3] >> (7 - (bit & 7))) & 1) {
                fill_rect(x + (bit % font::kCjkSize) * fs, gy + (bit / font::kCjkSize) * fs, fs, fs, color);
              }
            }
          } else {
            text_ui(x + 2, y, "?", f, color);
          }
        }
        x += font::kCjkSize * fs + fs;
        continue;
      }
      if (font::drawable(cp)) {
        if (!empty_win) {
          const char* bits = font::glyph(cp);
          const int gy = y + std::max(0, static_cast<int>(face.ascent) - font::kGlyphHeight * fs);
          for (int row = 0; row < font::kGlyphHeight; ++row)
            for (int col = 0; col < font::kGlyphWidth; ++col)
              if (bits[row * font::kGlyphWidth + col] == '#') fill_rect(x + col * fs, gy + row * fs, fs, fs, color);
        }
        x += font::kCellWidth * fs;
        continue;
      }
      g = ui_font::find(face, '?');
      if (!g) {
        x += font::kCellWidth * fs;
        continue;
      }
    }

    if (!empty_win && g->w > 0 && g->h > 0) {
      const int gx = x + g->x_off;
      const int gy = y + g->y_off;
      // Skip decoding completely when the glyph misses this framebuffer window.
      if (gy + g->h > win0 && gy < win1 && gx + g->w > 0 && gx < w_) {
        const uint8_t* p = face.data + g->offset;
        const int total = static_cast<int>(g->w) * static_cast<int>(g->h);
        int idx = 0;
        while (idx < total) {
          const uint8_t tag = *p++;
          if (tag < 0x40) {
            idx += static_cast<int>(tag) + 1;  // transparent run
          } else if (tag < 0x80) {
            int count = static_cast<int>(tag - 0x40) + 1;
            while (count > 0 && idx < total) {
              const int row = idx / g->w;
              const int col = idx % g->w;
              const int span = std::min(count, static_cast<int>(g->w) - col);
              fill_rect(gx + col, gy + row, span, 1, color);
              idx += span;
              count -= span;
            }
          } else {
            const int count = static_cast<int>(tag - 0x80) + 1;
            for (int k = 0; k < count && idx < total; ++k, ++idx) {
              const uint8_t byte = p[k >> 1];
              const uint8_t a4 = (k & 1) ? (byte & 0x0Fu) : (byte >> 4);
              if (a4 > 0) {
                const uint8_t a8 = static_cast<uint8_t>((a4 << 4) | a4);
                blend_pixel(gx + (idx % g->w), gy + (idx / g->w), color, a8);
              }
            }
            p += (count + 1) >> 1;
          }
        }
      }
    }
    x += g->x_adv;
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

// Widths are in code points (font::length): a UTF-8 letter is one column.
namespace {

// A wrap unit: a run of narrow characters, or one wide character, which may break anywhere.
struct Unit {
  std::string_view text;
  size_t cols;
  bool space_before;  // separated from the previous unit by a space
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
      units.push_back({para.substr(start, j - start), 2, space});
      i = j;
    } else {
      size_t cols = 0;
      while (i < para.size() && para[i] != ' ') {
        size_t k = i;
        if (font::columns(font::next(para, k)) == 2) break;
        ++cols;
        i = k;
      }
      units.push_back({para.substr(start, i - start), cols, space});
    }
    space = false;
  }
  return units;
}

}  // namespace

// Widths are in display columns (font::length): narrow letters take one, wide characters two.
std::vector<std::string> wrap_text(std::string_view text, int max_chars) {
  std::vector<std::string> lines;
  const size_t max = static_cast<size_t>(max_chars < 1 ? 1 : max_chars);
  size_t i = 0;
  while (i <= text.size()) {
    size_t nl = text.find('\n', i);
    std::string_view para = text.substr(i, nl == std::string_view::npos ? std::string_view::npos : nl - i);
    std::string line;
    size_t line_cols = 0;
    for (const Unit& u : split_units(para)) {
      std::string_view word = u.text;
      size_t cols = u.cols;
      // A narrow word longer than a line is cut at the line width.
      while (cols > max) {
        if (!line.empty()) {
          lines.push_back(line);
          line.clear();
          line_cols = 0;
        }
        const size_t cut = font::prefix(word, max);
        lines.emplace_back(word.substr(0, cut));
        word.remove_prefix(cut);
        cols = font::length(word);
      }
      if (word.empty()) continue;
      // CJK text has no spaces: only narrow words are joined with one.
      const size_t gap = (!line.empty() && u.space_before) ? 1 : 0;
      if (line_cols + gap + cols > max && !line.empty()) {
        lines.push_back(line);
        line.clear();
        line_cols = 0;
      } else if (gap) {
        line.push_back(' ');
        ++line_cols;
      }
      line.append(word);
      line_cols += cols;
    }
    lines.push_back(line);
    if (nl == std::string_view::npos) break;
    i = nl + 1;
  }
  while (!lines.empty() && lines.back().empty()) lines.pop_back();
  return lines;
}

std::string fit_ui(std::string_view s, int max_px, UiFont f) {
  if (max_px <= 0 || s.empty()) return {};
  if (Canvas::text_ui_width(s, f) <= max_px) return std::string(s);
  const ui_font::Face& face = ui_font::face(f);
  const int ell_w = Canvas::text_ui_width("..", f);
  const int budget = max_px - ell_w;
  if (budget <= 0) {
    size_t i = 0;
    int w = 0;
    while (i < s.size()) {
      size_t next = i;
      const int gw = glyph_advance(face, font::next(s, next));
      if (w + gw > max_px) break;
      w += gw;
      i = next;
    }
    return std::string(s.substr(0, i));
  }
  size_t i = 0;
  int w = 0;
  while (i < s.size()) {
    size_t next = i;
    const int gw = glyph_advance(face, font::next(s, next));
    if (w + gw > budget) break;
    w += gw;
    i = next;
  }
  return std::string(s.substr(0, i)) + "..";
}

std::vector<std::string> wrap_text_ui(std::string_view text, int max_px, UiFont f) {
  std::vector<std::string> lines;
  if (max_px <= 0) return lines;
  const ui_font::Face& face = ui_font::face(f);
  const int space_w = glyph_advance(face, ' ');
  size_t i = 0;
  while (i <= text.size()) {
    const size_t nl = text.find('\n', i);
    const std::string_view para = text.substr(i, nl == std::string_view::npos ? std::string_view::npos : nl - i);
    std::string line;
    int line_px = 0;
    for (const Unit& u : split_units(para)) {
      std::string_view word = u.text;
      int word_px = Canvas::text_ui_width(word, f);
      // Break words wider than the line itself at UTF-8 code-point boundaries.
      while (word_px > max_px && !word.empty()) {
        if (!line.empty()) {
          lines.push_back(line);
          line.clear();
          line_px = 0;
        }
        size_t pos = 0;
        int acc = 0;
        while (pos < word.size()) {
          size_t next = pos;
          const int gw = glyph_advance(face, font::next(word, next));
          if (pos > 0 && acc + gw > max_px) break;
          acc += gw;
          pos = next;
        }
        lines.emplace_back(word.substr(0, pos));
        word.remove_prefix(pos);
        word_px = Canvas::text_ui_width(word, f);
      }
      if (word.empty()) continue;
      const int gap = (!line.empty() && u.space_before) ? space_w : 0;
      if (line_px + gap + word_px > max_px && !line.empty()) {
        lines.push_back(line);
        line.clear();
        line_px = 0;
      } else if (gap) {
        line.push_back(' ');
        line_px += space_w;
      }
      line.append(word);
      line_px += word_px;
    }
    lines.push_back(line);
    if (nl == std::string_view::npos) break;
    i = nl + 1;
  }
  while (!lines.empty() && lines.back().empty()) lines.pop_back();
  return lines;
}

}  // namespace hg
