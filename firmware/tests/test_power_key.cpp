#include "power_key.hpp"

#include "check.hpp"

namespace {
using Event = hg::PowerKey::Event;

// Polls every 100 ms, as the app does, and returns the one event seen (None when there was none).
struct Finger {
  hg::PowerKey key;
  int64_t now = 0;
  int events = 0;
  Event run(bool down, int64_t ms) {
    Event seen = Event::None;
    events = 0;
    for (const int64_t end = now + ms; now < end; now += 100) {
      const Event e = key.poll(down, now);
      if (e != Event::None) {
        seen = e;
        ++events;
      }
    }
    return seen;
  }
};
}  // namespace

TEST("power key: the press that switched the board on neither darkens the screen nor powers it off") {
  Finger f;
  CHECK(f.run(true, 6000) == Event::None);  // held well past the power-off time
  CHECK(f.run(false, 300) == Event::None);
  CHECK(f.run(true, 300) == Event::None);
  CHECK(f.run(false, 300) == Event::Press);  // the next one counts
  CHECK(f.run(true, 3000) == Event::Hold);
}

TEST("power key: a hold is reported once, at its time, and its release is not a press") {
  Finger f;
  f.run(false, 300);
  CHECK(f.run(true, 2500) == Event::None);
  CHECK(f.run(true, 5000) == Event::Hold);
  CHECK_EQ(f.events, 1);
  CHECK(f.run(false, 500) == Event::None);
}

TEST("power key: the first press after a hold the device outlived resumes it, later ones are plain") {
  Finger f;
  f.run(false, 300);
  CHECK(f.run(true, 3000) == Event::Hold);
  f.run(false, 300);
  f.run(true, 200);
  CHECK(f.run(false, 300) == Event::Resume);
  f.run(true, 200);
  CHECK(f.run(false, 300) == Event::Press);
}
