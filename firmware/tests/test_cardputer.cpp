#include "check.hpp"
#include "cardputer_keys.hpp"
#include "cardputer_compose.hpp"
#include "hg/ui.hpp"

namespace {
/** Encode a physical 4x14 key position as a TCA8418 7x8 FIFO event.
 * Synthetic presses/releases exercise decoding without an I2C device; they
 * do not establish that the real keyboard wiring has been physically checked.
 */
uint8_t event(int row, int col, bool down = true) {
  return (col / 2 * 10 + row + (col % 2) * 4 + 1) | (down ? 0x80 : 0);
}
using Kind = hg::CardputerKeys::Kind;
struct Panel : hg::Display {
  std::vector<uint16_t> pixels = std::vector<uint16_t>(240 * 135);
  int flushes = 0;
  hg::DisplayInfo info() const override { return {240, 135, true, true}; }
  uint16_t* framebuffer() override { return pixels.data(); }
  void flush(uint16_t, uint16_t) override { ++flushes; }
};
}

TEST("Cardputer: FIFO press/release and Shift follow the printed keyboard") {
  hg::CardputerKeys keys;
  CHECK_EQ(keys.feed(event(1, 1)).text, 'q');
  CHECK_EQ(keys.feed(event(1, 1)).kind, Kind::None);
  CHECK_EQ(keys.feed(event(1, 1, false)).kind, Kind::None);
  keys.feed(event(2, 1));  // Shift
  CHECK_EQ(keys.feed(event(1, 1)).text, 'Q');
  keys.feed(event(1, 1, false));
  CHECK_EQ(keys.feed(event(0, 2)).text, '@');
  keys.feed(event(2, 1, false));
  CHECK_EQ(keys.feed(event(3, 13)).text, ' ');
}

TEST("Cardputer: Fn navigation does not become text, reset clears lost modifiers") {
  hg::CardputerKeys keys;
  keys.feed(event(2, 0));
  CHECK_EQ(keys.feed(event(2, 11)).kind, Kind::Up);
  CHECK_EQ(keys.feed(event(3, 11)).kind, Kind::Down);
  CHECK_EQ(keys.feed(event(0, 0)).kind, Kind::Cancel);
  CHECK_EQ(keys.feed(event(2, 13)).kind, Kind::Settings);
  CHECK_EQ(keys.feed(event(1, 2)).kind, Kind::None);
  keys.reset();
  CHECK_EQ(keys.feed(event(1, 2)).text, 'w');
  CHECK_EQ(keys.feed(0).kind, Kind::None);
  CHECK_EQ(keys.feed(0xff).kind, Kind::None);
  CHECK_EQ(keys.feed(0x89).kind, Kind::None);  // unwired scan column 8
}

TEST("Cardputer: every printed character survives its own press and release") {
  hg::CardputerKeys keys;
  int characters = 0;
  for (int row = 0; row < 4; ++row) for (int col = 0; col < 14; ++col) {
    const auto key = keys.feed(event(row, col));
    if (key.kind == Kind::Character) ++characters;
    keys.feed(event(row, col, false));
  }
  CHECK_EQ(characters, 48);  // 56 minus five modifiers, Tab, Enter, Backspace
}

namespace {
struct LayoutStorage : hg::Storage {
  std::string saved;
  bool writable = true;
  std::optional<std::string> get(std::string_view key) override {
    CHECK_EQ(key, "kb_layout");
    return saved;
  }
  bool set(std::string_view key, std::string_view value) override {
    CHECK_EQ(key, "kb_layout");
    if (writable) saved = value;
    return writable;
  }
  void erase(std::string_view) override { CHECK(false); }
};
}

TEST("Cardputer: Ctrl+Space toggles once per press, Fn and plain Space still work") {
  hg::CardputerKeys keys;
  keys.feed(event(3, 0));  // Ctrl
  CHECK_EQ(keys.feed(event(3, 13)).kind, Kind::ToggleLayout);
  CHECK_EQ(keys.feed(event(3, 13)).kind, Kind::None);
  keys.feed(event(3, 13, false));
  CHECK_EQ(keys.feed(event(3, 13)).kind, Kind::ToggleLayout);
  keys.feed(event(3, 13, false));
  keys.feed(event(2, 0));  // Fn
  CHECK_EQ(keys.feed(event(3, 13)).kind, Kind::None);
  keys.reset();
  CHECK_EQ(keys.feed(event(3, 13)).text, ' ');
}

TEST("Cardputer: Russian keyboard, mixed text, deletion and storage") {
  Panel panel;
  LayoutStorage storage;
  hg::CardputerCompose editor(panel);
  CHECK(editor.keyboard_layout().empty());
  editor.enable_layouts(storage);
  CHECK(editor.keyboard_layout().empty());
  editor.next_layout();
  CHECK(!editor.active());
  CHECK_EQ(editor.keyboard_layout(), "RU");
  for (char ch : std::string("`qwertyuiop[]asdfghjkl;'zxcvbnm,./~QWERTYUIOP{}ASDFGHJKL:\"ZXCVBNM<>? @#$^&|"))
    editor.append(ch);
  CHECK_EQ(editor.draft(), "ёйцукенгшщзхъфывапролджэячсмитьбю.ЁЙЦУКЕНГШЩЗХЪФЫВАПРОЛДЖЭЯЧСМИТЬБЮ, \"№;:?/");
  editor.close();
  hg::CardputerCompose restored(panel);
  restored.enable_layouts(storage);
  CHECK_EQ(restored.keyboard_layout(), "RU");
  for (char ch : std::string("Ghbdtn#")) restored.append(ch);
  restored.backspace();
  restored.backspace();
  CHECK_EQ(restored.draft(), "Приве");
  restored.append('n');
  restored.toggle_layout();
  for (char ch : std::string(", Hermes!")) restored.append(ch);
  CHECK_EQ(restored.draft(), "Привет, Hermes!");
  CHECK_EQ(storage.saved, "en-ru");
  storage.writable = false;
  restored.toggle_layout();
  CHECK_EQ(restored.keyboard_layout(), "EN");
  CHECK_EQ(storage.saved, "en-ru");
}

TEST("Cardputer: 256 Cyrillic characters, no partial UTF-8") {
  Panel panel;
  LayoutStorage storage;
  hg::CardputerCompose editor(panel);
  editor.enable_layouts(storage);
  editor.next_layout();
  std::string expected;
  for (int i = 0; i < 256; ++i) { editor.append('z'); expected += "я"; }
  editor.append('a');
  CHECK_EQ(editor.draft(), expected);
  editor.backspace();
  editor.append('z');
  CHECK_EQ(editor.draft(), expected);
}

TEST("Cardputer: layout badge updates on Ready and while typing") {
  Panel panel;
  LayoutStorage storage;
  hg::CardputerCompose editor(panel);
  editor.enable_layouts(storage);
  editor.next_layout();
  editor.toggle_layout();
  hg::Ui ui(editor);
  hg::UiModel model;
  model.screen = hg::Screen::Ready;
  model.hint = "hold G0 to talk";
  ui.render(model);
  const auto en = panel.pixels;
  editor.toggle_layout();
  ui.render(model);
  const auto ru = panel.pixels;
  CHECK(en != ru);
  CHECK(std::equal(en.begin(), en.begin() + 124 * 240, ru.begin()));
  editor.append('z');
  const auto draft = panel.pixels;
  editor.toggle_layout();
  CHECK(!std::equal(draft.begin(), draft.begin() + 16 * 240, panel.pixels.begin()));
  CHECK_EQ(editor.draft(), "я");
  editor.close();
  ui.render(model);
  CHECK(en == panel.pixels);
}

TEST("Cardputer: every printed key in both layers has a visible glyph") {
  for (const auto& layout : hg::keyboard::layouts) {
    CHECK_EQ(hg::font::length(layout.plain), size_t(47));
    CHECK_EQ(hg::font::length(layout.shifted), size_t(47));
    for (auto layer : {layout.plain, layout.shifted}) {
      for (size_t i = 0; i < layer.size();) {
        const auto cp = hg::font::next(layer, i);
        CHECK(hg::font::drawable(cp));
        CHECK(cp == '?' || hg::font::glyph_rows(cp) != hg::font::glyph_rows('?'));
      }
    }
  }
}

TEST("Cardputer: extra layouts, accents, mixed languages and disabling") {
  Panel panel;
  LayoutStorage storage;
  storage.saved = "unknown";
  hg::CardputerCompose edit(panel);
  edit.enable_layouts(storage);
  edit.toggle_layout();
  CHECK(!edit.active());
  CHECK(edit.keyboard_layout().empty());
  CHECK_EQ(storage.saved, "unknown");
  auto type = [&](const char* keys) {
    for (char ch : std::string_view(keys)) edit.append(ch);
  };
  auto verify = [&](const char* badge, const char* keys, const char* text) {
    edit.next_layout();
    CHECK_EQ(edit.keyboard_layout(), badge);
    type(keys);
    CHECK_EQ(edit.draft(), text);
    edit.close();
  };
  verify("RU", "Ghbdtn?", "Привет,");
  verify("UA", "Vs[Q]}'\"\\|", "МіхЙїЇєЄґҐ");
  verify("DE", "Yz[];'-", "Zyü+öäß");
  verify("FR", "Qqzwm;2[e", "Aawz,méê");
  verify("ES", ";:'a\"u", "ñÑáü");
  verify("IT", "[{;'-", "èéòà'");
  verify("PT", ";:\\a]e", "çÇãé");
  type("] ");
  CHECK_EQ(edit.draft(), "´");
  edit.backspace();
  type("]");
  edit.toggle_layout();
  type("a");
  CHECK_EQ(edit.draft(), "´a");
  hg::CardputerCompose boot(panel);
  boot.enable_layouts(storage);
  CHECK_EQ(boot.keyboard_layout(), "EN");
  boot.toggle_layout();
  CHECK_EQ(boot.keyboard_layout(), "PT");
  edit.close();
  edit.next_layout();
  CHECK(edit.keyboard_layout().empty());
  type("qwerty");
  CHECK_EQ(edit.draft(), "qwerty");
}

TEST("Cardputer: composing survives core redraw and closing restores the UI") {
  Panel panel;
  hg::CardputerCompose compose(panel);
  hg::Ui ui(compose);
  hg::UiModel model;
  model.screen = hg::Screen::Ready;
  model.title = "Cardputer";
  model.body = "Ready";
  ui.render(model);
  const auto ready = panel.pixels;
  compose.append('h'); compose.append('i');
  CHECK_EQ(compose.draft(), "hi");
  const auto editor = panel.pixels;
  ui.invalidate();
  ui.render(model);
  CHECK(panel.pixels == editor);
  compose.backspace();
  CHECK_EQ(compose.draft(), "h");
  for (int i = 0; i < 300; ++i) compose.append('x');
  CHECK_EQ(compose.draft().size(), hg::CardputerCompose::kLimit);
  compose.close();
  ui.render(model);  // no model change: proxy must still force repaint
  CHECK(panel.pixels == ready);
  CHECK(!compose.active());
  CHECK(compose.draft().empty());
}
