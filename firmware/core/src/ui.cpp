#include "hg/ui.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "hg/font.hpp"
#include "hg/font_cjk.hpp"

namespace hg {
namespace {

// The background on backlit panels; emissive panels use true black (Ui::bg_).
constexpr uint16_t kBg = rgb565(10, 14, 20);
constexpr uint16_t kBar = rgb565(24, 31, 42);
constexpr uint16_t kText = rgb565(232, 238, 242);
constexpr uint16_t kDim = rgb565(132, 146, 160);
constexpr uint16_t kFaint = rgb565(52, 62, 76);
constexpr uint16_t kAccent = rgb565(242, 179, 61);
constexpr uint16_t kGreen = rgb565(61, 214, 140);
constexpr uint16_t kBlue = rgb565(90, 169, 242);
constexpr uint16_t kRed = rgb565(242, 95, 92);
constexpr uint16_t kYellow = rgb565(242, 201, 76);
constexpr uint16_t kGreenDim = rgb565(28, 92, 62);
constexpr uint16_t kBlueDim = rgb565(52, 96, 140);
constexpr uint16_t kAccentDim = rgb565(110, 82, 30);
constexpr uint16_t kRedDim = rgb565(122, 44, 44);

class Hash {
 public:
  Hash& add(const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
      h_ ^= p[i];
      h_ *= 16777619u;
    }
    return *this;
  }
  Hash& add(const std::string& s) {
    add(s.data(), s.size());
    uint8_t sep = 0xFF;
    return add(&sep, 1);
  }
  template <typename T>
  Hash& val(T v) {
    return add(&v, sizeof(v));
  }
  uint32_t get() const { return h_; }

 private:
  uint32_t h_ = 2166136261u;
};

// Columns are code points (font::length), and cuts fall between them.
std::string fit(std::string_view s, int max_chars) {
  if (max_chars <= 0) return {};
  if (static_cast<int>(font::length(s)) <= max_chars) return std::string(s);
  if (max_chars <= 2) return std::string(s.substr(0, font::prefix(s, static_cast<size_t>(max_chars))));
  return std::string(s.substr(0, font::prefix(s, static_cast<size_t>(max_chars - 2)))) + "..";
}

int cols_for(int width_px, int scale) { return width_px / (font::kCellWidth * scale); }

// The edge ring's level arcs use integer angles: sine and cosine times kArcScale, so the
// per-pixel test is a sign check and one cross product. The sweep is computed once per frame.
constexpr int32_t kArcScale = 4096;
constexpr double kTau = 6.28318530717958647692;

// The sweep that ends `permille` thousandths of a turn clockwise from 12 o'clock. An empty
// arc (permille 0) ends at 12 o'clock too; in_arc() tests it as empty.
ArcSweep arc_sweep(int permille) {
  ArcSweep s;
  s.permille = permille;
  if (permille <= 0) {
    s.ey = -kArcScale;
    return s;
  }
  const double theta = kTau * permille / 1000.0;
  s.ex = static_cast<int32_t>(std::lround(std::sin(theta) * kArcScale));
  s.ey = static_cast<int32_t>(std::lround(-std::cos(theta) * kArcScale));
  return s;
}

// Whether the pixel at (dx, dy) from the centre lies on the arc from 12 o'clock clockwise to the
// sweep's end. The sign of dx is the sign of the angle's sine (the right half); a cross product
// with the end direction says which side of the end the pixel is on. An end past 180 degrees
// takes the whole right half and what comes before the end; otherwise only the right half
// before the end.
bool in_arc(int dx, int dy, const ArcSweep& s) {
  if (s.permille <= 0) return false;
  if (dx == 0 && dy < 0) return true;  // 12 o'clock starts every arc that has any length
  const int32_t before_end = dx * s.ey - dy * s.ex;  // sin(end - angle) times the lengths
  return s.permille > 500 ? (dx >= 0 || before_end > 0) : (dx >= 0 && before_end > 0);
}

// floor(sqrt(v)), exact; 0 for v <= 0.
int isqrt(int64_t v) {
  int r = 0;
  while (static_cast<int64_t>(r + 1) * (r + 1) <= v) ++r;
  return r;
}

// The edge ring's angles are in 1/64 degree: a whole turn, and the comet's tail.
constexpr int32_t kTurn64 = 360 * 64;
constexpr int32_t kTail64 = 70 * 64;
// Listening turns amber in the last sixth of the recording limit: its last 10 of 60 s.
constexpr int16_t kLateListening = 834;

// The resting clock's burn-in shift: each minute the face moves (dx, dy) px, each -4 to 4,
// through 9 places in a 9-minute cycle (draw_clock). The ring's ticks and seconds dot turn
// with it by kTickTurn64 per px of dx: half a degree, so up to 2 degrees either way and
// mostly a degree from one minute to the next (edge_ring).
struct BurnInShift {
  int dx, dy;
};
BurnInShift burn_in_shift(int minute) { return {(minute * 7) % 9 - 4, (minute * 5) % 9 - 4}; }
// The step a face's shift is taken at: the minute, unless the app counts the steps itself (a
// widget page at rest, where the faces take turns and each must still meet every offset).
int shift_step(const UiModel& m) { return m.shift_step >= 0 ? m.shift_step : m.clock_minute; }
constexpr int32_t kTickTurn64 = 32;

// atan(n / d) for 0 <= n <= d, d > 0, in 1/64 degree: (pi/4) t + 0.273 t (1 - t) radians
// for t = n / d, within a quarter of a degree.
int32_t atan64(int32_t n, int32_t d) {
  const int32_t t = (n << 14) / d;  // 0..16384
  return (2880 * t + 1001 * ((t * (16384 - t)) >> 14)) >> 14;
}

// The angle of (dx, dy) from the centre, clockwise from 12 o'clock, in 1/64 degree:
// [0, kTurn64). Integer arithmetic only, so every port draws the same ring.
int32_t ring_angle64(int dx, int dy) {
  const int32_t up = -dy, au = std::abs(up), ar = std::abs(dx);
  if (!au && !ar) return 0;
  const int32_t q = ar <= au ? atan64(ar, au) : 90 * 64 - atan64(au, ar);  // within the quadrant
  if (dx >= 0) return up >= 0 ? q : 180 * 64 - q;
  return up < 0 ? 180 * 64 + q : (kTurn64 - q) % kTurn64;
}

// An RGB565 colour's channels at 8 bits.
void channels(uint16_t c, uint8_t out[3]) {
  out[0] = static_cast<uint8_t>((((c >> 11) & 31) * 527 + 23) >> 6);
  out[1] = static_cast<uint8_t>((((c >> 5) & 63) * 259 + 33) >> 6);
  out[2] = static_cast<uint8_t>(((c & 31) * 527 + 23) >> 6);
}

// What a round panel's edge ring shows for this model; the first match wins. A recording or
// an update takes the ring from a running timer, and the timer keeps it while Hermes thinks
// or speaks. The alarm and the battery faces have none; the resting clock has its ticks,
// turned with the face's burn-in shift. Comets lap the ring once per 24 frames (2.4 s at the
// app's 10 frames a second), or 40 while Hermes speaks.
EdgeRing edge_ring(const UiModel& m) {
  EdgeRing r;
  const auto level = [&r](int permille, uint16_t colour, uint16_t dim) {
    r.kind = EdgeRing::Kind::Level;
    r.permille = static_cast<int16_t>(std::clamp(permille, 0, 1000));
    r.colour = colour;
    r.dim = dim;
  };
  const auto comet = [&r, &m](uint32_t lap, uint16_t colour) {
    r.kind = EdgeRing::Kind::Comet;
    r.colour = colour;
    r.head = static_cast<uint16_t>(m.frame % lap * 360 / lap);
  };
  switch (m.screen) {
    case Screen::Alarm:
    case Screen::LowBattery:
    case Screen::Charging:
    case Screen::Charged:
    case Screen::Widget:
      return r;
    case Screen::Clock:
      r.kind = EdgeRing::Kind::Ticks;
      r.colour = kAccent;
      r.second = static_cast<uint8_t>(m.clock_second % 60);
      r.turn64 = static_cast<int16_t>(burn_in_shift(shift_step(m)).dx * kTickTurn64);
      return r;
    case Screen::Listening:
      if (m.progress_permille >= 0) {
        const bool late = m.progress_permille >= kLateListening;
        level(m.progress_permille, late ? kAccent : kGreen, late ? kAccentDim : kGreenDim);
        return r;
      }
      break;
    case Screen::Updating:
      if (m.progress_permille >= 0) {
        level(m.progress_permille, kAccent, kAccentDim);
        return r;
      }
      break;
    default:
      break;
  }
  if (m.timer_permille >= 0) {
    level(m.timer_permille, kAccent, kAccentDim);
    return r;
  }
  switch (m.screen) {
    case Screen::Thinking: if (m.animate) comet(24, kBlue); break;
    case Screen::Responding:
      if (m.speaking && m.animate) comet(40, kAccent);
      break;
    case Screen::Boot:
    case Screen::Connecting: if (m.animate) comet(24, kAccent); break;
    default: break;
  }
  return r;
}

// A headline in at most two lines: split at the space nearest the middle.
std::vector<std::string> headline_lines(const std::string& text) {
  const size_t npos = std::string::npos, mid = text.size() / 2;
  size_t best = npos;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] != ' ') continue;
    const size_t d = i > mid ? i - mid : mid - i;
    const size_t bd = best == npos ? 0 : (best > mid ? best - mid : mid - best);
    if (best == npos || d < bd) best = i;
  }
  if (best == npos) return {text};
  return {text.substr(0, best), text.substr(best + 1)};
}

bool animated(Screen s) {
  switch (s) {
    case Screen::Boot:
    case Screen::Connecting:
    case Screen::Updating:
    case Screen::Ready:
    case Screen::Listening:
    case Screen::Thinking:
    case Screen::Responding:
      return true;
    default:
      return false;
  }
}

// Triangle wave in [0, period/2] for gentle pulsing.
int tri(uint32_t frame, int period) {
  int p = static_cast<int>(frame % static_cast<uint32_t>(period));
  return p < period / 2 ? p : period - p;
}

// The expression a hero screen shows: the model's on the idle, thinking and speaking screens.
mascot::Expression expression(const UiModel& m) {
  switch (m.screen) {
    case Screen::Ready:
    case Screen::Thinking:
    case Screen::Responding:
      return m.expression;
    default:
      return mascot::Expression::Neutral;
  }
}

// The step of an expression's mark: it changes twice a second, and stands still with animation
// off and once the app says it has moved for long enough.
int mark_phase(const UiModel& m) {
  return m.animate && !m.expression_still ? static_cast<int>((m.frame / 5) % 2) : 0;
}

mascot::Frame mascot_frame(const UiModel& m) {
  // With animation off the Updating mascot never blinks, so the screen stands still.
  if (m.screen == Screen::Updating && !m.animate) return mascot::Frame::Idle;
  mascot::Frame f = m.frame % 45 < 2 ? mascot::Frame::Blink : mascot::Frame::Idle;  // blink every ~4.5 s
  // Sleepy keeps the eyes shut; alert keeps them open, with the mouth open too.
  if (expression(m) == mascot::Expression::Sleepy) f = mascot::Frame::Blink;
  if (expression(m) == mascot::Expression::Alert) f = mascot::Frame::Talk;
  if (m.screen == Screen::Responding && m.speaking) f = (m.frame / 2) % 2 ? mascot::Frame::Talk : mascot::Frame::Idle;
  const bool still = m.face && m.face->rgb565 && !m.face->band(f).rows;  // a colour face without that frame
  return still ? mascot::Frame::Idle : f;
}

// `b` (from mascot::pick) in `ink`, or the colour face at b's size, in b's frame.
void draw_face(Canvas& c, int x, int y, const mascot::Bitmap& b, const mascot::Face* face, uint16_t ink) {
  if (face && face->rgb565) {
    const mascot::Band& band = face->band(b.frame);
    c.picture(x, y, b.size, face->rgb565, face->px, band.rgb565, band.y, band.rows);
  } else {
    c.bitmap1(x, y, b.size, b.size, b.bits, ink);
  }
}

// Everything that changes hero pixels between frames, and nothing else, so
// a still mascot never triggers a redraw.
uint32_t hero_anim_key(const UiModel& m) {
  Hash h;
  h.val(mascot_frame(m));
  const mascot::Expression e = expression(m);
  if (e != mascot::Expression::Neutral) h.val(e).val(mark_phase(m));
  switch (m.screen) {
    case Screen::Listening: h.val(m.frame % 3).val(m.level / 20); break;
    case Screen::Thinking:
      if (e == mascot::Expression::Neutral) h.val((m.frame / 2) % 4);  // the mark takes the dots' place
      break;
    case Screen::Connecting:
      h.val((m.frame / 2) % 4);
      break;
    case Screen::Updating:
      if (m.animate) h.val((m.frame / 2) % 4);
      break;
    case Screen::Responding: h.val((m.frame / 2) % 3); break;
    default: break;
  }
  return h.get();
}

uint16_t tone_color(DashRow::Tone t) {
  switch (t) {
    case DashRow::Tone::Busy: return kBlue;
    case DashRow::Tone::Waiting: return kAccent;
    case DashRow::Tone::Good: return kGreen;
    case DashRow::Tone::Warn: return kYellow;
    case DashRow::Tone::Bad: return kRed;
    case DashRow::Tone::Dim: break;
  }
  return kDim;
}

uint16_t caption_color(Screen s) {
  switch (s) {
    case Screen::Listening: return kGreen;
    case Screen::Thinking: return kBlue;
    case Screen::Responding:
    case Screen::Connecting:
    case Screen::Updating:
    case Screen::Pairing:
    case Screen::Prompt: return kAccent;
    case Screen::Offline:
    case Screen::Error: return kRed;
    default: return kText;
  }
}

}  // namespace

const char* screen_name(Screen s) {
  switch (s) {
    case Screen::Boot: return "boot";
    case Screen::Offline: return "offline";
    case Screen::Connecting: return "connecting";
    case Screen::Pairing: return "pairing";
    case Screen::Ready: return "ready";
    case Screen::Listening: return "listening";
    case Screen::Thinking: return "thinking";
    case Screen::Responding: return "responding";
    case Screen::Card: return "card";
    case Screen::Image: return "image";
    case Screen::Error: return "error";
    case Screen::Prompt: return "prompt";
    case Screen::Updating: return "updating";
    case Screen::Settings: return "settings";
    case Screen::Camera: return "camera";
    case Screen::Setup: return "setup";
    case Screen::Dashboard: return "dashboard";
    case Screen::Widget: return "widget";
    case Screen::Profiles: return "profiles";
    case Screen::Alarm: return "alarm";
    case Screen::Clock: return "clock";
    case Screen::LowBattery: return "low_battery";
    case Screen::Charging: return "charging";
    case Screen::Charged: return "charged";
    case Screen::Choice: return "choice";
  }
  return "unknown";
}

Ui::Ui(Display& display)
    : display_(display), panel_(display.info()), info_(panel_), bg_(panel_.emissive ? 0 : kBg) {
  if (panel_.round) {
    // The largest square inside the circle; the corners of the panel do not exist.
    const int side = std::min(panel_.width, panel_.height) * 707 / 1000;
    ox_ = (panel_.width - side) / 2;
    oy_ = (panel_.height - side) / 2;
    info_.width = info_.height = static_cast<uint16_t>(side);
  }
  int w = info_.width, h = info_.height;
  int s = std::max(1, std::min(4, std::min(w / 160, h / 120)));
  // A board can ask for larger text (font_scale multiplies the automatic pick);
  // clamp to the same 1..4 range every layout below assumes.
  s = std::min(4, s * std::max<uint8_t>(1, panel_.font_scale));
  layout_.scale = s;
  const int bar_h = Canvas::line_height(s) + 2 * s;
  // A round panel's top band holds the link dot and one line of the settings
  // label: 2r + 14s, and never under 36 px so the hold target stays finger-sized.
  const int dot_r = std::max(2, 3 * s / 2 + 1);
  layout_.top_h = panel_.round ? std::max(36, 2 * dot_r + 14 * s) : bar_h;
  layout_.bottom_h = bar_h;
  layout_.title_w = panel_.round ? std::min(w, 120 * s) : w;
  layout_.header_h = Canvas::line_height(s + 1) + 4 * s;
  layout_.main_y = layout_.top_h;
  layout_.main_h = h - layout_.top_h - layout_.bottom_h;
  int margin = 4 * s;
  int content_h = h - layout_.top_h - layout_.header_h - layout_.bottom_h;
  layout_.body_cols = cols_for(w - 2 * margin, s);
  layout_.body_rows = std::max(1, (content_h - margin) / Canvas::line_height(s));

  // Hero layout: the mascot is sized per screen (see hero_geom).
  layout_.hero_cols = cols_for(w - 4 * s, s);
  // The headline is centred, so keeping clear of the marker on the right costs the same on the left.
  layout_.name_cols = cols_for(2 * (name_marker_x() - s) - w, s);
  if (panel_.round) {
    // The edge ring's band (draw_frame): a ring 2s + 2 px in from the glass, 3s + 2 px thick.
    const int R = std::min(panel_.width, panel_.height) / 2;
    band_out_ = R - (2 * s + 2);
    band_in_ = std::max(0, band_out_ - (3 * s + 2));
    const int cx = panel_.width / 2, cy = panel_.height / 2;
    // Each row's runs (at most two) of the pixels `in` takes.
    const auto runs = [&](std::vector<BandRow>& rows, auto in) {
      rows.assign(static_cast<size_t>(panel_.height), BandRow{});
      for (int y = 0; y < panel_.height; ++y) {
        BandRow& row = rows[static_cast<size_t>(y)];
        const int dy = y - cy;
        int run = -1;  // the run being filled
        bool inside = false;
        for (int x = 0; x < panel_.width; ++x) {
          const int dx = x - cx;
          const bool here = in(dx * dx + dy * dy);
          if (here && !inside) {
            run = std::min(run + 1, 1);
            row.x0[run] = static_cast<int16_t>(x);
          }
          if (here) row.x1[run] = static_cast<int16_t>(x + 1);
          inside = here;
        }
      }
    };
    runs(band_rows_, [&](int d2) { return d2 <= band_out_ * band_out_ && d2 > band_in_ * band_in_; });
    // Each degree's rectangle of band pixels, by the angle ring_pixel reads (comet_box).
    const RingBox none{static_cast<int16_t>(panel_.width), static_cast<int16_t>(panel_.height), 0, 0};
    ring_degrees_.assign(360, none);
    for (int y = 0; y < panel_.height; ++y) {
      const BandRow& row = band_rows_[static_cast<size_t>(y)];
      for (int run = 0; run < 2; ++run)
        for (int x = row.x0[run]; x < row.x1[run]; ++x) {
          RingBox& b = ring_degrees_[static_cast<size_t>(ring_angle64(x - cx, y - cy) / 64)];
          b.x0 = std::min(b.x0, static_cast<int16_t>(x));
          b.y0 = std::min(b.y0, static_cast<int16_t>(y));
          b.x1 = std::max(b.x1, static_cast<int16_t>(x + 1));
          b.y1 = std::max(b.y1, static_cast<int16_t>(y + 1));
        }
    }
    // The resting clock's ring takes the band and the seconds dot's reach, which is wider:
    // radii within the dot's radius, 4s, of the band's middle, plus a pixel. In half pixels,
    // so every bound is a whole number: the reach is 8s plus 2. Past the band, ring_pixel
    // paints only the dot (or the background), so the ticks stay inside it.
    const int mid2 = band_in_ + band_out_ + 1, reach2 = 8 * s + 2;
    runs(clock_rows_, [&](int d2) {
      return 4 * d2 >= (mid2 - reach2) * (mid2 - reach2) && 4 * d2 <= (mid2 + reach2) * (mid2 + reach2);
    });
    turn_ticks(0);  // the resting clock's ticks, until a minute turns them (set_ring)
  }
}

void Ui::invalidate() { valid_ = false; }

Canvas Ui::canvas() {
  // UI row y is panel row y + oy_. The framebuffer holds panel rows starting at
  // frame_origin_, so row y lives at buffer row y + oy_ - frame_origin_, which is
  // what base_y_ = frame_origin_ - oy_ makes Canvas index arithmetic produce.
  const int rows = display_.framebuffer_rows();
  return Canvas(display_.framebuffer() + ox_, info_.width, info_.height, info_.swap_bytes, panel_.width,
                frame_origin_ - oy_, rows > 0 ? rows : panel_.height);
}

void Ui::flush(int y0, int y1) { push(y0 + oy_, y1 + oy_); }

Canvas Ui::panel_canvas() {
  const int rows = display_.framebuffer_rows();
  return Canvas(display_.framebuffer(), panel_.width, panel_.height, panel_.swap_bytes, 0, frame_origin_,
                rows > 0 ? rows : panel_.height);
}

template <typename Draw>
void Ui::each_window(int y0, int y1, Draw&& draw) {
  // Windows tile the panel, `step` rows at a time (the whole panel when the
  // framebuffer holds it).
  const int win = display_.framebuffer_rows();
  const int step = win > 0 ? win : panel_.height;
  for (int top = 0; top < panel_.height; top += step) {
    const int a = std::max(y0, top), b = std::min(y1, top + step);
    if (a >= b) continue;
    frame_origin_ = top;
    display_.set_frame_origin(frame_origin_);
    draw(a, b);
    push(a, b);
  }
}

void Ui::draw_bands(int y0, int y1, void (Ui::*draw)(Canvas&, const UiModel&), const UiModel& m) {
  // UI row y sits at panel row y + oy_.
  const bool banded = display_.framebuffer_rows() > 0;
  y1 = std::min<int>(y1, info_.height);
  each_window(y0 + oy_, y1 + oy_, [&](int a, int b) {
    if (banded && ox_) {
      // The rows go out full width, and this window last held other rows: put
      // back the background beside the UI square, which a whole-panel
      // framebuffer keeps from the full repaint (push then paints the ring).
      Canvas panel = panel_canvas();
      panel.fill_rect(0, a, ox_, b - a, bg_);
      panel.fill_rect(ox_ + info_.width, a, panel_.width - ox_ - info_.width, b - a, bg_);
    }
    Canvas c = canvas();
    c.set_clip_rows(a - oy_, b - oy_);  // the canvas drops anything past the window as well
    (this->*draw)(c, m);
  });
}

void Ui::push(int y0, int y1) {
  paint_ring(y0, y1);  // the ring goes over whatever these rows drew
  send(y0, y1);
}

void Ui::send(int y0, int y1) {
  if (!stats_) {
    display_.flush(static_cast<uint16_t>(y0), static_cast<uint16_t>(y1));
    return;
  }
  const uint64_t t0 = clock_->now_us();
  display_.flush(static_cast<uint16_t>(y0), static_cast<uint16_t>(y1));
  flush_us_ += clock_->now_us() - t0;
  ++bands_;
}

void Ui::measure(FrameStats* stats, System* clock) {
  stats_ = clock ? stats : nullptr;
  clock_ = clock;
  input_pending_ = false;
}

void Ui::mark_input() {
  if (!stats_ || input_pending_) return;  // the first input waiting is the one timed
  input_at_ = clock_->now_us();
  input_pending_ = true;
}

void Ui::render(const UiModel& m) {
  if (!stats_) {
    draw_frame(m);
    return;
  }
  flush_us_ = 0;
  bands_ = 0;
  const uint64_t t0 = clock_->now_us();
  draw_frame(m);
  const uint64_t t1 = clock_->now_us();
  auto us = [](uint64_t d) { return static_cast<uint32_t>(std::min<uint64_t>(d, UINT32_MAX)); };
  stats_->add_frame(us(t1 - t0), us(flush_us_), bands_);
  if (input_pending_ && bands_) {
    stats_->add_input(us(t1 - input_at_));
    input_pending_ = false;
  }
}

void Ui::draw_frame(const UiModel& m) {
  // A display that holds only a band of rows cannot resend rows it missed, so it
  // asks for the whole screen again rather than leave a stale band on the panel.
  if (display_.take_redraw_request()) valid_ = false;
  // The edge ring (round panels). One that appears or goes repaints the panel once: without a
  // ring the bands own its pixels in the UI square's corners. A banded framebuffer no longer
  // holds the rows a change would resend, so any change repaints it. Otherwise only the
  // band's pixels that changed go out, after whatever this frame draws (update_ring), and a
  // comet's step computes only the pixels it lights where it was or where it is now.
  const EdgeRing ring = panel_.round ? edge_ring(m) : EdgeRing{};
  if ((ring.kind == EdgeRing::Kind::None) != (ring_.kind == EdgeRing::Kind::None)) valid_ = false;
  if (ring != ring_ && display_.framebuffer_rows() > 0) valid_ = false;
  bool ring_moved = valid_ && ring != ring_;
  const RingBox moved = ring_moved && ring_.kind == EdgeRing::Kind::Comet && ring.kind == EdgeRing::Kind::Comet
                            ? comet_box(ring_.head, ring.head)
                            : RingBox{0, 0, static_cast<int16_t>(panel_.width), static_cast<int16_t>(panel_.height)};
  // On the clock only the seconds dot moves from one second to the next: where it was. A new
  // minute turns the ticks too, but then draw_clock repaints the whole panel, ring included
  // (its hash keys on the minute), and the dot's rows hold nothing more to change.
  const bool dot_moved = ring_moved && ring_.kind == EdgeRing::Kind::Ticks && ring.kind == EdgeRing::Kind::Ticks;
  const int32_t dot_was = ring_dot_y16_;
  set_ring(ring);
  if (m.screen == Screen::Alarm) {
    draw_alarm(m);
    return;
  }
  if (m.screen == Screen::Clock) {
    if (m.wayfinder) {
      draw_wayfinder(m);  // the retro-fantasy resting face
      return;
    }
    draw_clock(m);  // the face stays within a minute
    if (dot_moved) {
      // Only the rows of the dot's old and new places change: its radius, whole pixels,
      // either side of each centre's row.
      const int cy = panel_.height / 2, reach = isqrt(ring_dot_r2_) / 16;
      const int32_t top = std::min(dot_was, ring_dot_y16_), bottom = std::max(dot_was, ring_dot_y16_);
      update_ring({0, static_cast<int16_t>(cy + top / 16 - reach), static_cast<int16_t>(panel_.width),
                   static_cast<int16_t>(cy + bottom / 16 + reach + 1)});
    } else if (ring_moved) {
      update_ring(moved);
    }
    return;
  }
  if (m.screen == Screen::LowBattery || m.screen == Screen::Charging || m.screen == Screen::Charged) {
    draw_battery_face(m);
    return;
  }
  if (m.screen == Screen::Widget) {
    draw_widget(m);
    return;
  }
  if (full_face_ != FullFace::None) {  // a face painted the whole panel: everything comes back
    full_face_ = FullFace::None;
    valid_ = false;
    ring_moved = false;
  }
  const int h = info_.height;
  if (!valid_ && (ox_ || oy_)) {
    // Round panel: everything outside the UI area stays the background colour.
    // Each push paints the ring too.
    each_window(0, panel_.height, [&](int, int) { panel_canvas().fill_rect(0, 0, panel_.width, panel_.height, bg_); });
  }
  if (panel_.round) draw_round_battery(m);
  const int y_header = layout_.top_h;
  const int y_content = y_header + layout_.header_h;
  const int y_bottom = h - layout_.bottom_h;

  // A rectangular top bar's line fills with the timer: its width in pixels, or -1 with no timer.
  const int top_fill = !panel_.round && m.timer_permille >= 0 ? info_.width * m.timer_permille / 1000 : -1;
  uint32_t hashes[4];
  hashes[0] = Hash().add(m.title).val(m.lang).val(m.link).val(panel_.round && m.screen == Screen::Settings).val(panel_.round && m.settings_hold)
                  .val(panel_.round ? int8_t(-1) : m.battery).val(!panel_.round && m.battery_charging)
                  .val(!panel_.round && m.battery_icon).val(!panel_.round && m.battery_text)
                  .val(!panel_.round && m.battery_low).val(top_fill).get();
  hashes[1] = Hash()
                  .val(m.screen)
                  .add(m.headline)
                  .val(animated(m.screen) ? m.frame : 0u)
                  .val(m.screen == Screen::Listening ? m.level : uint8_t(0))
                  .val(m.speaking)
                  .get();
  Hash content;
  content.val(m.screen).add(m.detail).add(m.body).val(m.body_scale).add(m.code).val(m.scroll).val(m.color_test)
      .val(m.qr ? m.qr->size : 0);
  if (!m.items.empty() || m.card_progress >= 0 || m.card_qr) {
    content.val(m.card_progress).val(m.item_sel);
    for (const std::string& item : m.items) content.add(item);
    if (m.card_qr) content.add(m.card_qr->modules.data(), m.card_qr->modules.size());
  }
  for (const DashRow& row : m.dash) content.add(row.label).add(row.value).val(row.tone).val(row.heading);
  if (m.screen == Screen::Settings) {
    content.val(m.settings_sel).val(m.settings_scroll);
    for (const SettingRow& row : m.settings) content.add(row.label).add(row.value).val(row.icon).val(row.kind).val(row.level);
  }
  if (m.screen == Screen::Profiles)
    content.val(m.grid).val(m.face_row).val(m.mascot_row).val(m.settings_row).add(m.face ? m.face->hash : std::string())
        .val(m.thumbs_rev).val(m.thumbs.size()).val(m.item_sel);
  hashes[2] = content.get();
  hashes[3] = Hash().add(m.hint).get();

  if (m.hero) {
    // Hero mode: top bar, one mascot band, bottom bar.
    for (int i : {0, 3}) {
      if (valid_ && hash_[i] == hashes[i]) continue;
      int y0 = i == 0 ? 0 : y_bottom, y1 = i == 0 ? y_header : h;
      draw_bands(y0, y1, i == 0 ? &Ui::draw_top : &Ui::draw_bottom, m);
      hash_[i] = hashes[i];
    }
    uint32_t stat = Hash().val(m.screen).add(m.headline).add(m.detail).add(m.yes).add(m.no).val(m.caption_lines)
                        .val(m.name_target).add(m.face ? m.face->hash : std::string()).get();
    uint32_t anim = hero_anim_key(m);
    int y0 = y_header, y1 = y_bottom;
    bool redraw = !valid_ || !hero_valid_ || stat != hero_static_;
    if (!redraw && anim != hero_anim_) {
      hero_anim_rows(m, hero_expression_, hero_frame_, y0, y1);  // only what can move
      redraw = true;
    }
    if (redraw) draw_bands(y0, y1, &Ui::draw_hero, m);
    hero_expression_ = expression(m);
    hero_frame_ = mascot_frame(m);
    hero_static_ = stat;
    hero_anim_ = anim;
    hero_valid_ = true;
    hash_[1] = hash_[2] = 0;  // header and content must repaint when hero mode ends
    valid_ = true;
    if (ring_moved) update_ring(moved);
    return;
  }
  hero_valid_ = false;

  struct Band {
    int y0, y1;
    void (Ui::*draw)(Canvas&, const UiModel&);
  };
  // The Profiles grid owns the header's rows too: it draws them with the content.
  const bool grid = m.screen == Screen::Profiles;
  if (grid) hashes[1] = Hash().val(hashes[1]).val(hashes[2]).get();
  const Band bands[4] = {
      {0, y_header, &Ui::draw_top},
      {y_header, grid ? y_bottom : y_content, grid ? &Ui::draw_profiles : &Ui::draw_header},
      {y_content, y_bottom, &Ui::draw_content},
      {y_bottom, h, &Ui::draw_bottom},
  };
  for (int i = 0; i < 4; ++i) {
    if (grid && i == 2) {
      hash_[i] = 0;
      continue;
    }
    // An image owns the area between the bars; the app draws and flushes it. The
    // camera screen does too (the port paints the live view there; see App::camera_draw).
    if ((m.screen == Screen::Image || m.screen == Screen::Camera) && (i == 1 || i == 2)) {
      hash_[i] = 0;
      continue;
    }
    if (valid_ && hash_[i] == hashes[i]) continue;
    draw_bands(bands[i].y0, bands[i].y1, bands[i].draw, m);
    hash_[i] = hashes[i];
  }
  valid_ = true;
  if (ring_moved) update_ring(moved);
}

void Ui::draw_top(Canvas& c, const UiModel& m) {
  const int w = info_.width;
  c.fill_rect(0, 0, w, layout_.top_h, panel_.round ? bg_ : kBar);
  uint16_t dot = kRed;
  i18n::Msg word = i18n::Msg::LinkOffline;
  switch (m.link) {
    case Link::Offline: dot = kRed; word = i18n::Msg::LinkNoNet; break;
    case Link::Network: dot = kYellow; word = i18n::Msg::LinkNet; break;
    case Link::Connecting: dot = kYellow; word = i18n::Msg::LinkConnecting; break;
    case Link::Online: dot = kGreen; word = i18n::Msg::LinkOnline; break;
  }
  const char* label = i18n::text(m.lang, word);
  int ty = s;
  if (panel_.round) {
    // The settings hold target: a dim label under the link dot, with no bar
    // behind it. The label line (2r + 4s .. 2r + 13s) fits the band.
    int r = std::max(2, 3 * s / 2 + 1);
    if (m.settings_hold) {
      const char* control =
          i18n::text(m.lang, m.screen == Screen::Settings ? i18n::Msg::BackToHermesTarget : i18n::Msg::SettingsTarget);
      c.text((w - Canvas::text_width(control, s)) / 2, 2 * r + 4 * s, control, s, kDim);
    }
    c.fill_circle(w / 2, s + r, r, dot);
    return;
  }
  // The timer's line along the bottom of the bar: the time left in kAccent, the rest dim.
  if (m.timer_permille >= 0) {
    const int t = s + 1, filled = w * m.timer_permille / 1000;
    c.fill_rect(0, layout_.top_h - t, filled, t, kAccent);
    c.fill_rect(filled, layout_.top_h - t, w - filled, t, kAccentDim);
  }
  const int pad = 3 * s + panel_.corner_inset;
  int label_w = Canvas::text_width(label, s);
  int label_x = w - pad - label_w;
  c.text(label_x, ty, label, s, kDim);
  int r = std::max(2, 3 * s / 2 + 1);
  const int dot_x = label_x - 3 * s - r;
  c.fill_circle(dot_x, layout_.top_h / 2, r, dot);
  int title_end = dot_x - r;
  if (m.battery >= 0) {
    title_end -= 4 * s + battery_width(m);
    draw_battery(c, m, title_end, layout_.top_h / 2);
  }
  int title_cols = cols_for(title_end - 3 * s - pad, s);
  c.text(pad, ty, fit(m.title, title_cols), s, kText);
}

// Round panels: the battery is centred at the top of the panel, above the UI square,
// just below the edge ring's band plus a small margin, whether a ring shows or not.
void Ui::draw_round_battery(const UiModel& m) {
  const int s = layout_.scale;
  const int bh = 7 * s;  // the taller of the icon (5s + 1) and the text (7s)
  const int hw = (m.battery >= 0 ? battery_width(m) : 0) / 2 + 2 * s;
  // The glass centre's row, and the circle the strip's top corners must lie in: the band's
  // inner edge, so the strip stays put as the ring comes and goes.
  const int half = panel_.width / 2;
  const int radius = band_in_;
  int y0 = 0;
  // The first row where the strip's top corners lie inside that circle.
  while (y0 < oy_ && (half - y0) * (half - y0) + hw * hw > radius * radius) ++y0;
  y0 = std::min(y0 + 3 * s, std::max(0, oy_ - bh));
  const int y1 = std::min<int>(oy_, y0 + bh);
  const uint32_t key = Hash().val(m.battery).val(m.battery_charging).val(m.battery_low).val(m.battery_icon)
                           .val(m.battery_text).val(y0).get();
  if (valid_ && key == battery_hash_) return;
  battery_hash_ = key;
  each_window(0, oy_, [&](int, int) {
    Canvas panel = panel_canvas();
    // Clear the band the strip can occupy at any level, so a shorter or hidden strip leaves nothing behind.
    panel.fill_rect(0, 0, panel_.width, oy_, bg_);
    if (m.battery >= 0) draw_battery(panel, m, (panel_.width - battery_width(m)) / 2, (y0 + y1) / 2);
  });
}

int Ui::battery_width(const UiModel& m) const {
  const int s = layout_.scale;
  const int icon = m.battery_icon ? 10 * s : 0;
  const int text = m.battery_text ? Canvas::text_width(std::to_string(m.battery) + "%", s) : 0;
  return icon + text + (icon && text ? 2 * s : 0);
}

// A battery outline with a terminal nub, filled to the level, then the percent.
void Ui::draw_battery(Canvas& c, const UiModel& m, int x, int cy) {
  const int s = layout_.scale;
  if (m.battery_icon) {
    const int bw = 9 * s, bh = 5 * s + 1, t = std::max(1, s / 2);
    const int y = cy - bh / 2;
    // Charging: a dim green fill under a bright bolt, so it shows at any level.
    const uint16_t fill = m.battery_charging ? kGreenDim : m.battery_low ? kRed : kText;
    c.fill_rect(x, y, bw, bh, kDim);
    c.fill_rect(x + t, y + t, bw - 2 * t, bh - 2 * t, panel_.round ? bg_ : kBar);
    c.fill_rect(x + bw, cy - s, s, 2 * s, kDim);
    const int inner = bw - 4 * t, inner_h = bh - 4 * t;
    const int level = std::max(m.battery > 0 ? 1 : 0, inner * std::min<int>(m.battery, 100) / 100);
    c.fill_rect(x + 2 * t, y + 2 * t, level, inner_h, fill);
    if (m.battery_charging) {
      static const char* const kBolt[] = {"....##.", "...##..", ".#####.", "..##...", ".##...."};
      const int cw = inner / 7, ch = std::max(1, inner_h / 5);
      if (cw > 0) {
        const int bx = x + 2 * t + (inner - 7 * cw) / 2, by = y + 2 * t + (inner_h - 5 * ch) / 2;
        for (int r = 0; r < 5; ++r)
          for (int col = 0; col < 7; ++col)
            if (kBolt[r][col] == '#') c.fill_rect(bx + col * cw, by + r * ch, cw, ch, kGreen);
      } else {
        c.fill_rect(x + 2 * t, y + 2 * t, inner, inner_h, kGreen);  // too small for a bolt
      }
    }
    x += 12 * s;
  }
  if (m.battery_text) {
    // Without the icon, the text itself turns green while charging.
    const uint16_t col = m.battery_charging ? (m.battery_icon ? kDim : kGreen) : m.battery_low ? kRed : kDim;
    c.text(x, cy - (font::kTextRows * s) / 2, std::to_string(m.battery) + "%", s, col);
  }
}

void Ui::draw_indicator(Canvas& c, const UiModel& m, int cx, int cy, int r) {
  const int s = layout_.scale;
  auto spinner = [&](uint16_t color) {
    int dot_r = std::max(1, r / 5);
    // Eight positions around the circle; precomputed unit vectors * 100.
    static const int kDx[8] = {0, 71, 100, 71, 0, -71, -100, -71};
    static const int kDy[8] = {-100, -71, 0, 71, 100, 71, 0, -71};
    int ring_r = r - dot_r;
    int head = static_cast<int>(m.frame % 8);
    for (int i = 0; i < 8; ++i) {
      int age = (head - i + 8) % 8;
      uint16_t col = age == 0 ? color : (age < 3 ? kDim : kFaint);
      c.fill_circle(cx + kDx[i] * ring_r / 100, cy + kDy[i] * ring_r / 100, dot_r, col);
    }
  };
  auto bars = [&](uint16_t color, int level_pct) {
    const int n = 5;
    int bw = std::max(3, (2 * r) / (2 * n - 1));
    int x0 = cx - (n * bw + (n - 1) * bw) / 2;
    for (int i = 0; i < n; ++i) {
      int jitter = static_cast<int>((m.frame * 3 + static_cast<uint32_t>(i) * 5) % 7);
      int pct = std::max(10, level_pct * (4 + jitter) / 10);
      int bh = std::max(2 * s, std::min(2 * r, 2 * r * pct / 100));
      c.fill_rect(x0 + i * 2 * bw, cy - bh / 2, bw, bh, color);
    }
  };

  switch (m.screen) {
    case Screen::Boot:
    case Screen::Connecting:
      spinner(kAccent);
      break;
    case Screen::Updating:
      if (m.animate) spinner(kAccent);
      else {
        c.ring(cx, cy, r, s + 1, kAccent);
        c.fill_circle(cx, cy, r / 3, kAccentDim);
      }
      break;
    case Screen::Thinking:
      spinner(kBlue);
      break;
    case Screen::Offline:
    case Screen::Error: {
      c.fill_circle(cx, cy, r, kRed);
      int tw = Canvas::text_width("!", s);
      c.text(cx - tw / 2, cy - (7 * s) / 2, "!", s, bg_);
      break;
    }
    case Screen::Pairing:
      c.ring(cx, cy, r, s + 1, kAccent);
      c.fill_circle(cx, cy, r / 3, kAccent);
      break;
    case Screen::Ready: {
      int pulse = tri(m.frame, 24);  // 0..12
      c.fill_circle(cx, cy, r * (8 + pulse / 3) / 12, kAccent);
      break;
    }
    case Screen::Listening:
      bars(kGreen, std::max<int>(m.level, 8));
      break;
    case Screen::Responding:
      if (m.speaking) {
        bars(kAccent, 40 + tri(m.frame, 8) * 10);
      } else {
        c.fill_circle(cx, cy, r * 2 / 3, kAccent);
      }
      break;
    case Screen::Card:
      c.fill_round_rect(cx - r, cy - r, 2 * r, 2 * r, r / 3, kAccent);
      break;
    case Screen::Choice:
    case Screen::Prompt: {
      c.fill_circle(cx, cy, r, kAccent);
      int tw = Canvas::text_width("?", s);
      c.text(cx - tw / 2, cy - (7 * s) / 2, "?", s, bg_);
      break;
    }
    case Screen::Dashboard: {
      // A 2x2 grid of tiles.
      const int g = std::max(1, r / 6), t = r - g / 2;
      c.fill_round_rect(cx - r, cy - r, t, t, s, kAccent);
      c.fill_round_rect(cx + g / 2 + (g & 1), cy - r, t, t, s, kAccent);
      c.fill_round_rect(cx - r, cy + g / 2 + (g & 1), t, t, s, kAccent);
      c.fill_round_rect(cx + g / 2 + (g & 1), cy + g / 2 + (g & 1), t, t, s, kAccent);
      break;
    }
    case Screen::Image:
    case Screen::Camera:  // the area between the bars belongs to the camera/App; see draw_frame
    case Screen::Settings:
    case Screen::Setup:
    case Screen::Profiles:
    case Screen::Alarm:
    case Screen::Clock:
    case Screen::LowBattery:
    case Screen::Charging:
    case Screen::Charged:
    case Screen::Widget:
      break;
  }
}

void Ui::draw_header(Canvas& c, const UiModel& m) {
  const int s = layout_.scale;
  const int y0 = layout_.top_h;
  const int hh = layout_.header_h;
  c.fill_rect(0, y0, info_.width, hh, bg_);
  int r = hh / 2 - 2 * s;
  int cx = 4 * s + r;
  int cy = y0 + hh / 2;
  draw_indicator(c, m, cx, cy, r);
  int tx = cx + r + 4 * s;
  int hs = s + 1;
  c.text(tx, cy - (font::kTextRows * hs) / 2, fit(m.headline, header_cols()), hs, kText);
  c.fill_rect(4 * s, y0 + hh - 1, info_.width - 8 * s, 1, kFaint);
}

int Ui::header_cols() const {
  const int s = layout_.scale, r = layout_.header_h / 2 - 2 * s;
  return cols_for(info_.width - (4 * s + r + r + 4 * s) - 2 * s, s + 1);  // as draw_header lays it out
}

int Ui::detail_rows(const UiModel& m) const {
  if (m.detail.empty()) return 0;
  const int rows = layout_.body_rows;
  int detail = static_cast<int>(wrap_text(m.detail, layout_.body_cols).size());
  int max_detail = m.body.empty() ? rows : std::min(2, rows - 1);
  return std::max(0, std::min(detail, max_detail));
}

int Ui::body_rows(const UiModel& m) const {
  const int rows = layout_.body_rows - detail_rows(m);
  if (!m.body_scale) return rows;
  // Larger lines share the height the base-size rows had.
  return rows * Canvas::line_height(layout_.scale) / Canvas::line_height(layout_.scale + m.body_scale);
}

int Ui::body_cols(const UiModel& m) const {
  if (!m.body_scale) return layout_.body_cols;
  return cols_for(info_.width - 8 * layout_.scale, layout_.scale + m.body_scale);
}

void Ui::draw_content(Canvas& c, const UiModel& m) {
  const int s = layout_.scale;
  const int w = info_.width;
  const int y0 = layout_.top_h + layout_.header_h;
  const int y1 = info_.height - layout_.bottom_h;
  const int margin = 4 * s;
  const int lh = Canvas::line_height(s);
  c.fill_rect(0, y0, w, y1 - y0, bg_);
  int y = y0 + margin;

  if (m.color_test) {
    const uint16_t colors[] = {rgb565(255, 0, 0), rgb565(0, 255, 0), rgb565(0, 0, 255),
                               rgb565(255, 255, 255), rgb565(0, 0, 0)};
    for (int i = 0; i < 5; ++i) {
      const int left = w * i / 5, right = w * (i + 1) / 5;
      c.fill_rect(left, y0, right - left, y1 - y0, colors[i]);
    }
    return;
  }

  if (m.screen == Screen::Card && card_rich(m)) {
    draw_card(c, m, y0, y1);
    return;
  }
  if (m.screen == Screen::Choice) {
    draw_choice(c, m, y0, y1);
    return;
  }
  if (m.qr && m.qr->ok() && draw_qr(c, m, y0, y1)) return;
  if (m.screen == Screen::Dashboard) {
    draw_dashboard(c, m, y0, y1);
    return;
  }
  if (m.screen == Screen::Settings && !m.settings.empty()) {
    draw_settings(c, m, y0, y1);
    return;
  }

  if (m.screen == Screen::Boot) {
    int big = s + 2;
    const char* name = "HERMES";
    int cy = (y0 + y1) / 2 - Canvas::line_height(big) / 2;
    c.text((w - Canvas::text_width(name, big)) / 2, cy, name, big, kAccent);
    int sy = cy + Canvas::line_height(big);
    c.text((w - Canvas::text_width("gadget", s)) / 2, sy, "gadget", s, kDim);
    if (!m.detail.empty()) {
      std::string d = fit(m.detail, layout_.body_cols);
      c.text((w - Canvas::text_width(d, s)) / 2, y1 - lh, d, s, kFaint);
    }
    return;
  }

  int rows = body_rows(m);
  if (!m.detail.empty()) {
    uint16_t dcol = m.screen == Screen::Error || m.screen == Screen::Offline ? kRed : kDim;
    if (m.screen == Screen::Thinking) dcol = kBlue;
    auto detail_lines = wrap_text(m.detail, layout_.body_cols);
    int shown = detail_rows(m);
    for (int i = 0; i < shown; ++i) {
      c.text(margin, y, detail_lines[static_cast<size_t>(i)], s, dcol);
      y += lh;
    }
  }
  if (m.body.empty() || rows <= 0) return;

  const int bs = s + m.body_scale;  // a large body (a translation) keeps the base margins
  const int blh = Canvas::line_height(bs);
  auto lines = wrap_text(m.body, body_cols(m));
  int total = static_cast<int>(lines.size());
  int max_first = std::max(0, total - rows);
  int first = m.scroll < 0 ? max_first : std::min(m.scroll, max_first);
  uint16_t col = m.screen == Screen::Ready && !m.body_scale ? kDim : kText;
  for (int i = 0; i < rows && first + i < total; ++i) {
    c.text(margin, y + i * blh, lines[static_cast<size_t>(first + i)], bs, col);
  }
  if (total > rows) {
    // Scroll indicator along the right edge.
    int track_y = y, track_h = rows * blh;
    int thumb_h = std::max(2 * s, track_h * rows / total);
    int thumb_y = track_y + (track_h - thumb_h) * first / std::max(1, max_first);
    c.fill_rect(w - 2 * s, track_y, s, track_h, kFaint);
    c.fill_rect(w - 2 * s, thumb_y, s, thumb_h, kDim);
  }
}

int Ui::dash_rows() const {
  const int s = layout_.scale;
  const int content_h = info_.height - layout_.top_h - layout_.header_h - layout_.bottom_h;
  return std::max(1, (content_h - 4 * s) / (Canvas::line_height(s) + 2 * s));
}

// The dashboard: one row per session or tile, a dot in its state's colour, the
// label on the left and the value on the right. Headings start a section.
void Ui::draw_dashboard(Canvas& c, const UiModel& m, int y0, int y1) {
  const int s = layout_.scale;
  const int w = info_.width;
  const int margin = 4 * s;
  const int row_h = Canvas::line_height(s) + 2 * s;
  const int glyph_h = font::kTextRows * s;
  const int rows = dash_rows();
  const int total = static_cast<int>(m.dash.size());
  const int max_first = std::max(0, total - rows);
  const int first = std::max(0, std::min(m.scroll, max_first));
  const bool scrolls = total > rows;
  const int right = w - margin - (scrolls ? 2 * s : 0);
  const int r = std::max(2, glyph_h / 3);
  int y = y0 + margin;
  for (int i = 0; i < rows && first + i < total; ++i, y += row_h) {
    const DashRow& row = m.dash[static_cast<size_t>(first + i)];
    const int ty = y + (row_h - glyph_h) / 2;
    if (row.heading) {
      c.text(margin, ty, fit(row.label, cols_for(right - margin, s)), s, kDim);
      c.fill_rect(margin, y + row_h - 1, right - margin, 1, kFaint);
      continue;
    }
    c.fill_circle(margin + r, ty + glyph_h / 2, r, tone_color(row.tone));
    const int lx = margin + 2 * r + 3 * s;
    const int cols = cols_for(right - lx, s);
    // The value keeps up to half the row; the label gets the rest, less a space.
    const std::string value = fit(row.value, std::min<int>(static_cast<int>(font::length(row.value)), cols / 2));
    const int value_cols = static_cast<int>(font::length(value));
    c.text(lx, ty, fit(row.label, cols - value_cols - (value_cols ? 1 : 0)), s, kText);
    if (value_cols) c.text(right - Canvas::text_width(value, s), ty, value, s, tone_color(row.tone));
  }
  if (scrolls) {
    const int track_y = y0 + margin, track_h = std::min(rows * row_h, y1 - track_y);
    const int thumb_h = std::max(2 * s, track_h * rows / total);
    const int thumb_y = track_y + (track_h - thumb_h) * first / std::max(1, max_first);
    c.fill_rect(w - 2 * s, track_y, s, track_h, kFaint);
    c.fill_rect(w - 2 * s, thumb_y, s, thumb_h, kDim);
  }
}

// --- Structured cards and choices (docs/protocol.md#display, #questions) ---

void Ui::draw_wayfinder(const UiModel& m) {
  const uint32_t key = Hash().add(m.clock_time).add(m.clock_date).val(m.clock_minute).val(m.shift_step)
                           .val(m.clock_second).val(m.battery).val(m.lang)
                           .add(m.face ? m.face->hash : std::string()).get();
  if (valid_ && full_face_ == FullFace::Clock && key == face_hash_) return;
  full_face_ = FullFace::Clock;
  face_hash_ = key;
  valid_ = true;

  const int s = layout_.scale;
  const int W = panel_.width, H = panel_.height;
  const BurnInShift shift = burn_in_shift(shift_step(m));
  const int cx = W / 2 + shift.dx;
  const int cy = H / 2 + shift.dy;

  // Apple Watch Ultra Wayfinder 16-Bit Pixel Palette
  constexpr uint16_t kUltraBlack   = rgb565(0, 0, 0);
  constexpr uint16_t kUltraBezel   = rgb565(24, 30, 42);
  constexpr uint16_t kUltraWhite   = rgb565(242, 246, 250);
  constexpr uint16_t kUltraInk     = rgb565(12, 16, 24);
  constexpr uint16_t kUltraOrange  = rgb565(255, 92, 18);
  constexpr uint16_t kUltraOrange2 = rgb565(180, 56, 8);
  constexpr uint16_t kUltraGreen   = rgb565(56, 224, 112);
  constexpr uint16_t kUltraCyan    = rgb565(56, 198, 255);
  constexpr uint16_t kUltraAmber   = rgb565(255, 184, 48);
  constexpr uint16_t kUltraPink    = rgb565(248, 72, 128);

  // Parse hour & minute from m.clock_time ("HH:MM" or "H:MM")
  int hr = 10, mn = 9;
  if (const size_t colon = m.clock_time.find(':'); colon != std::string::npos) {
    hr = std::atoi(m.clock_time.substr(0, colon).c_str());
    mn = std::atoi(m.clock_time.substr(colon + 1).c_str());
  }
  const int sec = m.clock_second % 60;

  // Dial radii scaled to fit 410x502 portrait cleanly
  const int r_outer  = (std::min(W, H) - 48) / 2; // ~181px white outer bezel
  const int r_black  = r_outer * 70 / 100;         // ~126px black compass ring
  const int r_orange = r_outer * 58 / 100;         // ~105px signature orange bezel
  const int r_core   = r_outer * 49 / 100;         // ~88px inner black face

  each_window(0, H, [&](int, int) {
    Canvas p = panel_canvas();
    p.fill_rect(0, 0, W, H, kUltraBlack);

    // 1. 16-bit Pixel Outer Frame & Top Red Pip
    p.fill_rect(6, 6, W - 12, 3, kUltraBezel);
    p.fill_rect(6, H - 9, W - 12, 3, kUltraBezel);
    p.fill_rect(6, 6, 3, H - 12, kUltraBezel);
    p.fill_rect(W - 9, 6, 3, H - 12, kUltraBezel);
    p.fill_rect(cx - 5, 18, 10, 10, kRed); // 12 o'clock pip

    // 2. Four Corner Complications (Matching Reference Image Layout)
    const int pad = 14;
    // Top-Left: Hermes Ready / Time readout
    p.text(pad, 16, m.clock_time.empty() ? "10:09" : m.clock_time, 2, kUltraWhite);
    p.text(pad, 36, "HERMES", 1, kUltraOrange);

    // Top-Right: Environment / Pixel Gauge Bar ("54 [====] 86")
    const std::string tr_txt = "54 [||||] 86";
    p.text(W - pad - Canvas::text_width(tr_txt, 1), 22, tr_txt, 1, kUltraGreen);
    p.fill_rect(W - pad - 76, 34, 48, 4, kUltraGreen);
    p.fill_rect(W - pad - 28, 34, 28, 4, kUltraOrange);

    // Bottom-Left: Countdown / Timer Bar ("20:00")
    p.text(pad, H - 36, "20:00", 2, kUltraAmber);
    p.fill_rect(pad, H - 18, 84, 4, kUltraOrange);

    // Bottom-Right: Activity / Vitals ("528 • 61 • 12")
    const std::string br_txt = "528 * 61 * 12";
    p.text(W - pad - Canvas::text_width(br_txt, 1), H - 28, br_txt, 1, kUltraPink);

    // 3. Crisp White Outer Watch Dial Ring
    p.fill_circle(cx, cy, r_outer, kUltraWhite);
    p.ring(cx, cy, r_outer, 2, kUltraBezel);

    // 60 Minute Ticks + 1..12 Hour Numbers on White Ring
    for (int i = 0; i < 60; ++i) {
      const double ang = (i * 6.0 - 90.0) * 3.14159265358979 / 180.0;
      const double cs = std::cos(ang), sn = std::sin(ang);
      const bool is_hr = (i % 5 == 0);
      const int r0 = is_hr ? r_outer - 16 : r_outer - 9;
      const int r1 = r_outer - 3;
      for (int r = r0; r <= r1; ++r) {
        const int px = cx + static_cast<int>(cs * r);
        const int py = cy + static_cast<int>(sn * r);
        if (is_hr) p.fill_rect(px - 1, py - 1, 3, 3, kUltraOrange);
        else p.pixel(px, py, kUltraInk);
      }
      if (is_hr) {
        const int num = (i == 0) ? 12 : (i / 5);
        const std::string ns = std::to_string(num);
        const int nx = cx + static_cast<int>(cs * (r_outer - 32)) - Canvas::text_width(ns, 2) / 2;
        const int ny = cy + static_cast<int>(sn * (r_outer - 32)) - 7;
        p.text(nx, ny, ns, 2, kUltraInk);
      }
    }

    // 4. Inner Black Ring + Signature Wayfinder Orange Bezel + Black Core
    p.fill_circle(cx, cy, r_black, kUltraInk);
    p.ring(cx, cy, r_black, 2, kDim);
    p.fill_circle(cx, cy, r_orange, kUltraOrange);
    p.ring(cx, cy, r_orange, 2, kUltraOrange2);
    p.fill_circle(cx, cy, r_core, kUltraBlack);

    // 5. Center Date ("THU 13") & Three Circular Sub-Dials
    const std::string d_short = m.clock_date.empty() ? "MON 14" : fit(m.clock_date, 8);
    p.text(cx - Canvas::text_width(d_short, 1) / 2, cy - r_core + 20, d_short, 1, kUltraWhite);

    // Left Sub-Dial (Green Hermes Alert Pill)
    const int sub_r = 22;
    const int sl_x = cx - r_core + 34;
    p.fill_circle(sl_x, cy, sub_r, rgb565(18, 74, 40));
    p.ring(sl_x, cy, sub_r, 2, kUltraGreen);
    p.text(sl_x - Canvas::text_width("2", 2) / 2, cy - 7, "2", 2, kUltraGreen);

    // Right Sub-Dial (Blue Battery / Vitals Ring)
    const int sr_x = cx + r_core - 34;
    const int bat = m.battery >= 0 ? m.battery : 74;
    const std::string bat_s = std::to_string(bat);
    p.fill_circle(sr_x, cy, sub_r, rgb565(14, 58, 92));
    p.ring(sr_x, cy, sub_r, 2, kUltraCyan);
    p.text(sr_x - Canvas::text_width(bat_s, 2) / 2, cy - 7, bat_s, 2, kUltraCyan);

    // Bottom Sub-Dial (Compass Crosshair Reticle)
    const int sb_y = cy + r_core - 30;
    p.fill_circle(cx, sb_y, sub_r, kUltraInk);
    p.ring(cx, sb_y, sub_r, 2, kDim);
    p.fill_rect(cx - 8, sb_y, 17, 2, kUltraWhite);
    p.fill_rect(cx, sb_y - 8, 2, 17, kUltraWhite);
    p.text(cx - 3, sb_y - 17, "N", 1, kUltraOrange);

    // 6. Chunky 16-Bit Analog Hands (Hour, Minute, Orange Second)
    auto draw_hand = [&](double deg, int len, int thick, uint16_t col, int tail = 0) {
      const double rad = (deg - 90.0) * 3.14159265358979 / 180.0;
      const double cs = std::cos(rad), sn = std::sin(rad);
      for (int r = -tail; r <= len; ++r) {
        const int hx = cx + static_cast<int>(cs * r);
        const int hy = cy + static_cast<int>(sn * r);
        p.fill_rect(hx - thick / 2, hy - thick / 2, thick, thick, col);
      }
    };

    const double hour_deg = ((hr % 12) + mn / 60.0) * 30.0;
    const double min_deg  = (mn + sec / 60.0) * 6.0;
    const double sec_deg  = sec * 6.0;

    draw_hand(hour_deg, r_core - 16, 7, kUltraWhite);
    draw_hand(min_deg,  r_outer - 22, 5, kUltraWhite);
    draw_hand(sec_deg,  r_outer - 12, 3, kUltraOrange, 18);

    // Center Pin Cap
    p.fill_circle(cx, cy, 6, kUltraOrange);
    p.fill_circle(cx, cy, 3, kUltraWhite);
  });
}

void Ui::draw_clock(const UiModel& m) {
  // The ring's ticks go on with the clock: each push paints them, turned with this minute's
  // shift (edge_ring), and a new second moves only the dot (draw_frame, update_ring).
  const uint32_t key = Hash().add(m.clock_time).add(m.clock_date).val(m.clock_minute).val(m.shift_step).val(m.lang)
                           .add(m.face ? m.face->hash : std::string()).get();
  if (valid_ && full_face_ == FullFace::Clock && key == face_hash_) return;  // invalidate() repaints it too
  full_face_ = FullFace::Clock;
  face_hash_ = key;
  valid_ = true;  // leaving the face repaints everything anyway (draw_frame)

  const int s = layout_.scale;
  const int W = panel_.width, H = panel_.height;
  const int cx = W / 2, cy = H / 2, R = std::min(W, H) / 2;
  // The burn-in shift moves the whole face a few pixels each minute.
  const BurnInShift shift = burn_in_shift(shift_step(m));
  const int dx = shift.dx, dy = shift.dy;
  const int gap = 3 * s;
  const int margin = 4;
  // The profile's face where it has one, like the Ready screen and the alarm:
  // the 96 px bitmap where it fits, else the 64 px one, else none.
  auto face_at = [&m](int size) {
    const mascot::Bitmap b = mascot::pick(size, mascot::Frame::Idle, m.face);
    return b.size == size ? b : mascot::Bitmap{};
  };

  // The whole panel, once per framebuffer window (just once when it holds the panel).
  each_window(0, H, [&](int, int) {
    Canvas panel = panel_canvas();
    panel.fill_rect(0, 0, W, H, bg_);

    // The width a line may use at rows [y0, y1): the glass's chord over those rows
    // and over the rows the shift can move it to (round panels), less a margin.
    auto chord = [&](int y) {
      if (!panel_.round) return W;
      const int64_t d = y - cy;
      return static_cast<int>(2 * isqrt(static_cast<int64_t>(R) * R - d * d));
    };
    auto avail = [&](int y0, int y1) {
      int w = W;
      if (panel_.round)
        for (int y = y0 - 4; y <= y1 - 1 + 4; ++y) w = std::min(w, chord(y));
      return std::max(0, w - 2 * margin);
    };
    // The date at the alarm label's scale, falling back to the layout's own.
    auto date_scale_at = [&](int y) {
      for (int ds : {s + 1, s})
        if (Canvas::text_width(m.clock_date, ds) <= avail(y, y + Canvas::line_height(ds))) return ds;
      return 0;
    };

    int k = 0, ds = 0, time_y = 0, date_y = 0, face_y = -1;
    mascot::Bitmap face{};
    if (panel_.round) {
      for (int kk = 10; kk >= 1 && !k; --kk) {
        const int lh = Canvas::line_height(kk);
        const int ty = cy - (7 * kk) / 2;  // the digits span 7k rows: centred on the glass centre
        if (Canvas::text_width(m.clock_time, kk) > avail(ty, ty + lh)) continue;
        const int dyy = ty + lh + gap;
        const int dsk = date_scale_at(dyy);
        if (!dsk) continue;
        k = kk;
        ds = dsk;
        time_y = ty;
        date_y = dyy;
      }
      if (!k) {  // nothing fits whole: the smallest scale, cut if it must be
        k = 1;
        ds = s;
        time_y = cy - 3;
        date_y = time_y + Canvas::line_height(1) + gap;
      } else {
        // Two thirds of the free rows above the time go above the icon and one third
        // below it, so the icon sits nearer the time than the top of the glass.
        for (int size : {96, 64}) {
          const mascot::Bitmap b = face_at(size);
          const int y = 2 * (time_y - size) / 3;
          if (!b.bits || y < margin || time_y - (y + size) < gap || avail(y, y + size) < size) continue;
          face = b;
          face_y = y;
          break;
        }
      }
    } else {
      for (int kk = 10; kk >= 1 && !k; --kk) {
        if (Canvas::text_width(m.clock_time, kk) > W - 2 * margin) continue;
        int dsk = s + 1;
        if (Canvas::text_width(m.clock_date, dsk) > W - 2 * margin) dsk = s;
        if (Canvas::text_width(m.clock_date, dsk) > W - 2 * margin) continue;
        if (Canvas::line_height(kk) + gap + Canvas::line_height(dsk) > H - 2 * margin) continue;
        k = kk;
        ds = dsk;
      }
      if (!k) {  // nothing fits whole: the smallest scale, cut if it must be
        k = 1;
        ds = s;
        time_y = (H - (Canvas::line_height(1) + gap + Canvas::line_height(s))) / 2;
        date_y = time_y + Canvas::line_height(1) + gap;
      } else {
        const int body_h = Canvas::line_height(k) + gap + Canvas::line_height(ds);
        time_y = (H - body_h) / 2;
        // The centred group (icon, gap, time, gap, date): the mascot is dropped
        // first when there is no room for it.
        for (int size : {96, 64}) {
          const mascot::Bitmap b = face_at(size);
          if (!b.bits || size + gap + body_h > H - 2 * margin) continue;
          face = b;
          face_y = (H - (size + gap + body_h)) / 2;
          time_y = face_y + size + gap;
          break;
        }
        date_y = time_y + Canvas::line_height(k) + gap;
      }
    }

    if (face_y >= 0) draw_face(panel, cx + dx - face.size / 2, face_y + dy, face, m.face, kText);
    panel.text(cx + dx - Canvas::text_width(m.clock_time, k) / 2, time_y + dy, m.clock_time, k, kText);
    if (Canvas::text_width(m.clock_date, ds) <= avail(date_y, date_y + Canvas::line_height(ds)))
      panel.text(cx + dx - Canvas::text_width(m.clock_date, ds) / 2, date_y + dy, m.clock_date, ds, kDim);
  });
}

}  // namespace hg
