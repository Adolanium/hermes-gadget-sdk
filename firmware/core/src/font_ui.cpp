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

const Glyph* find(const Face& f, char32_t cp) {
  if (cp > 0xFFFFu || f.count == 0) return nullptr;
  const uint16_t target = static_cast<uint16_t>(cp);
  uint16_t lo = 0, hi = f.count;
  while (lo < hi) {
    const uint16_t mid = static_cast<uint16_t>(lo + (hi - lo) / 2);
    if (f.glyphs[mid].cp < target) lo = static_cast<uint16_t>(mid + 1);
    else hi = mid;
  }
  if (lo < f.count && f.glyphs[lo].cp == target) return &f.glyphs[lo];
  return nullptr;
}

bool has_all(UiFont f, std::string_view s) {
  if (s.empty()) return false;
  const Face& fc = face(f);
  for (size_t i = 0; i < s.size();) {
    const char32_t cp = font::next(s, i);
    if (!find(fc, cp)) return false;
  }
  return true;
}

}  // namespace hg::ui_font
