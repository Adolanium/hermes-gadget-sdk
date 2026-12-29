// Rows follow the printed 47 non-space character keys. Shift uses the second layer.
// Compact adaptations: no extra ISO key, Ukrainian ґ is on the backslash key.
#pragma once

#include "hg/font.hpp"

namespace hg::keyboard {
struct Layout {
  std::string_view id, badge, name, plain, shifted, accents;
};

inline constexpr Layout layouts[] = {
    {"en", "EN", "English",
     "`1234567890-=qwertyuiop[]\\asdfghjkl;'zxcvbnm,./",
     "~!@#$%^&*()_+QWERTYUIOP{}|ASDFGHJKL:\"ZXCVBNM<>?", ""},
    {"ru", "RU", "Russian",
     "ё1234567890-=йцукенгшщзхъ\\фывапролджэячсмитьбю.",
     "Ё!\"№;%:?*()_+ЙЦУКЕНГШЩЗХЪ/ФЫВАПРОЛДЖЭЯЧСМИТЬБЮ,", ""},
    {"uk", "UA", "Ukrainian",
     "'1234567890-=йцукенгшщзхїґфівапролджєячсмитьбю.",
     "₴!\"№;%:?*()_+ЙЦУКЕНГШЩЗХЇҐФІВАПРОЛДЖЄЯЧСМИТЬБЮ,", ""},
    {"de", "DE", "German",
     "^1234567890ß´qwertzuiopü+#asdfghjklöäyxcvbnm,.-",
     "°!\"§$%&/()=?`QWERTZUIOPÜ*'ASDFGHJKLÖÄYXCVBNM;:_", "^´`"},
    {"fr", "FR", "French",
     "²&é\"'(-è_çà)=azertyuiop^$*qsdfghjklmùwxcvbn,;:!",
     "~1234567890°+AZERTYUIOP¨£µQSDFGHJKLM%WXCVBN?./§", "^¨"},
    {"es", "ES", "Spanish",
     "º1234567890'¡qwertyuiop`+çasdfghjklñ´zxcvbnm,.-",
     "ª!\"·$%&/()=?¿QWERTYUIOP^*ÇASDFGHJKLÑ¨ZXCVBNM;:_", "`^´¨"},
    {"it", "IT", "Italian",
     "\\1234567890'ìqwertyuiopè+ùasdfghjklòàzxcvbnm,.-",
     "|!\"£$%&/()=?^QWERTYUIOPé*§ASDFGHJKLç°ZXCVBNM;:_", "^"},
    {"pt", "PT", "Portuguese",
     "\\1234567890'«qwertyuiop+´~asdfghjklçºzxcvbnm,.-",
     "|!\"#$%&/()=?»QWERTYUIOP*`^ASDFGHJKLÇªZXCVBNM;:_", "´`~^"},
};

// Every key and every composed glyph occupies one column in the editor.
inline std::string_view at(std::string_view text, size_t column) {
  text.remove_prefix(font::prefix(text, column));
  return text.substr(0, font::prefix(text, 1));
}

inline std::string_view translate(const Layout& layout, char key) {
  auto index = layouts[0].plain.find(key);
  if (index != std::string_view::npos) return at(layout.plain, index);
  index = layouts[0].shifted.find(key);
  return index == std::string_view::npos ? std::string_view{} : at(layout.shifted, index);
}

inline std::string_view compose(std::string_view accent, std::string_view key) {
  struct Pair { std::string_view accent, base, result; };
  static constexpr Pair pairs[] = {
      {"´", "aeiouyAEIOUY", "áéíóúýÁÉÍÓÚÝ"}, {"`", "aeiouAEIOU", "àèìòùÀÈÌÒÙ"},
      {"^", "aeiouAEIOU", "âêîôûÂÊÎÔÛ"}, {"~", "anoANO", "ãñõÃÑÕ"},
      {"¨", "aeiouyAEIOU", "äëïöüÿÄËÏÖÜ"}};
  for (const auto& p : pairs) {
    if (p.accent != accent) continue;
    const auto index = p.base.find(key);
    if (index != std::string_view::npos) return at(p.result, index);
  }
  return {};
}
}  // namespace hg::keyboard
