#pragma once

#include "hg/font.hpp"
#include "hg/ui.hpp"

namespace hg {
// Ready and the editor share one compact shortcut and current-layout badge.
inline bool draw_keyboard_hint(Canvas& c, int right, int center, std::string_view layout, int min_left = 0) {
  if (layout.empty()) return false;
  constexpr auto shortcut = "Ctrl+Space";
  const int chip = Canvas::text_width(layout, 1) + 10;
  const int left = right - chip - 6 - Canvas::text_width(shortcut, 1);
  if (left < min_left) return false;
  const int y = center - 3 - font::kAsciiYOffset;
  c.text(left, y, shortcut, 1, theme::kText);
  c.fill_round_rect(right - chip, center - 4, chip, 9, 3, theme::kAccent);
  c.text(right - chip + 5, y, layout, 1, theme::kBg);
  return true;
}
}  // namespace hg
