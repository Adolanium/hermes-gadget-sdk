#include "check.hpp"
#include "cardputer_keys.hpp"
#include "cardputer_v11.hpp"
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

static_assert(hg::v11_index(0, 0) == 43);
static_assert(hg::v11_index(7, 6) == 12);

TEST("Cardputer v1.1: 8 scans by 7 inputs cover each printed position once") {
  uint64_t seen = 0;
  for (int row = 0; row < 8; ++row) {
    for (int col = 0; col < 7; ++col) {
      const int pos = hg::v11_index(row, col);
      static constexpr int expected[8][7] = {
          {43,45,47,49,51,53,55}, {29,31,33,35,37,39,41}, {15,17,19,21,23,25,27}, {1,3,5,7,9,11,13},
          {42,44,46,48,50,52,54}, {28,30,32,34,36,38,40}, {14,16,18,20,22,24,26}, {0,2,4,6,8,10,12}};
      CHECK_EQ(pos, expected[row][col]);
      seen |= uint64_t{1} << pos;
    }
  }
  CHECK_EQ(seen, (uint64_t{1} << 56) - 1);
}
TEST("Cardputer v1.1: debounce, Fn before Esc, no repeat, recover after release") {
  hg::MatrixV11 matrix;
  hg::CardputerKeys keys;
  std::vector<hg::CardputerKeys::Key> out;
  auto scan = [&](uint64_t mask) {
    matrix.update(mask, [&](int pos, bool down) {
      auto k = keys.physical(pos, down);
      if (k.kind != Kind::None) out.push_back(k);
    });
  };
  constexpr uint64_t fn = 1ULL << 28, shift = 1ULL << 29;
  scan(1); scan(0); scan(fn | 1);
  CHECK(out.empty());
  scan(fn | 1); scan(fn | 1); scan(1); scan(1);
  CHECK_EQ(out.size(), size_t(1));
  CHECK_EQ(out.at(0).kind, Kind::Cancel);
  scan(0); scan(0); scan(1); scan(1);
  CHECK_EQ(out.at(1).text, '`');
  scan(shift | 2); scan(shift | 2);
  CHECK_EQ(out.at(2).text, '!');
  scan(0); scan(0); scan(1ULL << 14); scan(1ULL << 14);
  CHECK_EQ(out.at(3).kind, Kind::Settings);
}

TEST("Cardputer v1.1: shared clock excludes playback, handles abort and failed starts") {
  hg::AudioOwner bus;
  CHECK(bus.take(1));
  CHECK(!bus.take(2));
  bus.release(2);
  CHECK(!bus.take(2));
  bus.release(1);
  CHECK(bus.take(2));
  CHECK(!bus.take(1));
  bus.release(2);
  CHECK(!bus.enable(1, [] { return false; }));
  CHECK(bus.enable(1, [] { return true; }));
  bool called = false;
  CHECK(!bus.enable(2, [&] { called = true; return true; }));
  CHECK(!called);
  bus.release(1);
  CHECK(bus.take(2));
}

TEST("Cardputer v1.1: windowed draft editor matches full screen, including last short window") {
  struct Banded : Panel {
    int origin = 0;
    int framebuffer_rows() const override { return 32; }
    void set_frame_origin(int y) override { origin = y; }
    std::vector<uint16_t> screen = std::vector<uint16_t>(240 * 135);
    void flush(uint16_t a, uint16_t b) override {
      CHECK(a >= origin && b <= origin + 32);
      if (a >= origin && b <= origin + 32)
        std::copy(pixels.begin() + 240 * (a - origin), pixels.begin() + 240 * (b - origin),
                  screen.begin() + 240 * a);
    }
  } band;
  Panel full;
  hg::CardputerCompose a(full), b(band);
  CHECK_EQ(b.framebuffer_rows(), 32);
  for (char ch : std::string("Hello")) { a.append(ch); b.append(ch); }
  CHECK(full.pixels == band.screen);
}
