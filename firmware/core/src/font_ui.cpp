#include "hg/font_ui.hpp"

#include "hg/font.hpp"

namespace hg::ui_font {

const Face& face(UiFont f) {
  switch (f) {
    case UiFont::Sm: return kFaceSm;
    case UiFont::Md: return kFaceMd;
    case UiFont::Lg: return kFaceLg;
    case UiFont::DisplaySm: return kFaceDisplaySm;
    case UiFont::DisplayLg: return kFaceDisplayLg;
  }
  return kFaceMd;
}

bool find(const Face& f, char32_t cp, Glyph& out) {
  if (cp > 0xFFFFu) return false;
  uint16_t off = 0;
  if (f.ascii_off && cp >= 0x20u && cp <= 0x7Eu) {
    off = f.ascii_off[cp - 0x20u];
  } else {
    const uint16_t target = static_cast<uint16_t>(cp);
    uint16_t lo = 0, hi = f.extra_count;
    while (lo < hi) {
      const uint16_t mid = static_cast<uint16_t>(lo + (hi - lo) / 2);
      if (f.extra[mid].cp < target) lo = static_cast<uint16_t>(mid + 1);
      else hi = mid;
    }
    if (lo >= f.extra_count || f.extra[lo].cp != target) return false;
    off = f.extra[lo].offset;
  }
  const uint8_t* p = f.data + off;
  out.w = p[0];
  out.h = p[1];
  out.x_off = static_cast<int8_t>(p[2]);
  out.y_off = static_cast<int8_t>(p[3]);
  out.x_adv = p[4];
  out.bits = p + 5;
  return true;
}

bool has_all(UiFont f, std::string_view s) {
  if (s.empty()) return false;
  const Face& fc = face(f);
  Glyph g;
  for (size_t i = 0; i < s.size();) {
    if (!find(fc, font::next(s, i), g)) return false;
  }
  return true;
}

}  // namespace hg::ui_font
