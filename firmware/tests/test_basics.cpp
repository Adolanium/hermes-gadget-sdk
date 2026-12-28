#include <cmath>
#include <cstring>
#include <string>

#include "check.hpp"
#include "hg/canvas.hpp"
#include "hg/crypto.hpp"
#include "hg/json.hpp"
#include "hg/protocol.hpp"
#include "hg/vad.hpp"

using hg::json::Value;

namespace {

std::string sha_hex(const std::string& s) {
  auto d = hg::crypto::sha256(reinterpret_cast<const uint8_t*>(s.data()), s.size());
  return hg::crypto::hex(d.data(), d.size());
}

std::string hmac_hex(const std::string& key, const std::string& msg) {
  auto d = hg::crypto::hmac_sha256(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                                   reinterpret_cast<const uint8_t*>(msg.data()), msg.size());
  return hg::crypto::hex(d.data(), d.size());
}

}  // namespace

TEST("json: round trip preserves structure and escapes") {
  Value v;
  std::string err;
  CHECK(hg::json::parse(R"({"a":1,"b":[true,false,null],"c":"q\"\\\n\t","d":-2.5,"e":{}})", v, &err));
  CHECK_EQ(v["a"].as_int(), 1);
  CHECK(v["b"].is_array());
  CHECK_EQ(v["b"].size(), size_t(3));
  CHECK(v["b"][0].as_bool());
  CHECK(v["b"][2].is_null());
  CHECK_EQ(v["c"].as_string(), std::string("q\"\\\n\t"));
  CHECK_EQ(v["d"].as_number(), -2.5);
  Value back;
  CHECK(hg::json::parse(v.dump(), back));
  CHECK_EQ(back.dump(), v.dump());
}

TEST("json: unicode escapes decode to utf-8, including surrogate pairs") {
  Value v;
  CHECK(hg::json::parse(R"("\u00e9\u2014\ud83d\ude00")", v));
  CHECK_EQ(v.as_string(), std::string("\xC3\xA9\xE2\x80\x94\xF0\x9F\x98\x80"));
}

TEST("json: malformed input and excessive nesting are rejected") {
  Value v;
  CHECK(!hg::json::parse("{\"a\":}", v));
  CHECK(!hg::json::parse("[1,2", v));
  CHECK(!hg::json::parse("\"unterminated", v));
  CHECK(!hg::json::parse("{} extra", v));
  CHECK(!hg::json::parse("\"\\ud800\"", v));
  CHECK(!hg::json::parse("1e999", v));  // would be infinity
  std::string deep(40, '[');
  deep += std::string(40, ']');
  CHECK(!hg::json::parse(deep, v));
}

TEST("json: a number no integer can hold falls back instead of converting") {
  Value v;
  CHECK(hg::json::parse(R"([1e300,-1e300,9223372036854775808,-9223372036854775808,4611686018427387904,2.9])", v));
  CHECK_EQ(v[0].as_int(7), int64_t(7));
  CHECK_EQ(v[1].as_int(7), int64_t(7));
  CHECK_EQ(v[2].as_int(7), int64_t(7));  // 2^63: one past the largest
  CHECK_EQ(v[3].as_int(7), INT64_MIN);
  CHECK_EQ(v[4].as_int(7), int64_t(4611686018427387904));
  CHECK_EQ(v[5].as_int(7), int64_t(2));
}

TEST("json: missing keys and wrong types fall back safely") {
  Value v;
  CHECK(hg::json::parse(R"({"n":"x"})", v));
  CHECK(v["missing"].is_null());
  CHECK_EQ(v["n"].as_int(7), int64_t(7));
  CHECK_EQ(v["missing"]["deeper"].as_string(), std::string());
  CHECK_EQ(Value(3).dump(), std::string("3"));
  CHECK_EQ(Value(0.5).dump(), std::string("0.5"));
}

TEST("crypto: sha256 matches FIPS vectors") {
  CHECK_EQ(sha_hex(""), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  CHECK_EQ(sha_hex("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  CHECK_EQ(sha_hex(std::string(1000, 'a')),
           std::string("41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3"));
}

TEST("crypto: hmac-sha256 matches RFC 4231 vectors") {
  CHECK_EQ(hmac_hex(std::string(20, '\x0b'), "Hi There"),
           std::string("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"));
  CHECK_EQ(hmac_hex("Jefe", "what do ya want for nothing?"),
           std::string("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"));
  CHECK_EQ(hmac_hex(std::string(131, '\xaa'), "Test Using Larger Than Block-Size Key - Hash Key First"),
           std::string("60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"));
}

TEST("crypto: base64 round trips every length") {
  for (size_t n = 0; n < 40; ++n) {
    std::vector<uint8_t> data(n);
    for (size_t i = 0; i < n; ++i) data[i] = static_cast<uint8_t>(i * 37 + 11);
    std::string enc = hg::crypto::base64_encode(data.data(), data.size());
    std::vector<uint8_t> dec;
    CHECK(hg::crypto::base64_decode(enc, dec));
    CHECK(dec == data);
  }
  std::vector<uint8_t> out;
  CHECK(!hg::crypto::base64_decode("ab$d", out));
}

TEST("crypto: base64 into a buffer stops at its end") {
  uint8_t buf[4] = {0, 0, 0, 0xEE};
  size_t len = 0;
  CHECK(!hg::crypto::base64_decode("AAECAwQF", buf, 3, len));  // six bytes into three
  CHECK_EQ(buf[3], uint8_t(0xEE));
  CHECK(hg::crypto::base64_decode("AAEC", buf, 3, len));
  CHECK_EQ(len, size_t(3));
  CHECK(buf[0] == 0 && buf[1] == 1 && buf[2] == 2);
}

TEST("protocol: identity and auth mac match the host implementation") {
  // Vectors shared with tests/test_protocol.py (computed with Python hashlib/hmac).
  uint8_t key[32];
  for (int i = 0; i < 32; ++i) key[i] = static_cast<uint8_t>(i);
  std::string id = hg::proto::device_id_for_key(key, sizeof(key));
  CHECK_EQ(id, std::string("hg-630dcd2966c43366"));
  CHECK_EQ(hg::proto::auth_mac(key, sizeof(key), id, "bm9uY2Utbm9uY2Utbm9uY2U="),
           std::string("AMUEF53Phk8+1vHw7R8PgiDwlPd8rXUx+cgyYv1YJX0="));
  CHECK_EQ(hg::proto::ota_mac(key, sizeof(key), id, "AAECAwQFBgcICQoLDA0ODw==",
                              "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", 1234),
           std::string("ieymn+y1CMEJ5uX8yGz8VrXxT2KKjSOnzJC5qagTTwk="));
}

TEST("protocol: binary frame header round trips") {
  uint8_t buf[8] = {0};
  hg::proto::write_binary_header(buf, hg::proto::Channel::Audio, 7, 0x1234);
  hg::proto::BinaryFrame f;
  CHECK(hg::proto::parse_binary(buf, sizeof(buf), f));
  CHECK(f.channel == hg::proto::Channel::Audio);
  CHECK_EQ(f.stream, uint8_t(7));
  CHECK_EQ(f.seq, uint16_t(0x1234));
  CHECK_EQ(f.payload_len, size_t(4));
  uint8_t firmware[4] = {0x03, 2, 0, 0};
  CHECK(hg::proto::parse_binary(firmware, sizeof(firmware), f));
  CHECK(f.channel == hg::proto::Channel::Firmware);
  uint8_t bad[4] = {0x09, 0, 0, 0};
  CHECK(!hg::proto::parse_binary(bad, sizeof(bad), f));
}

TEST("canvas: word wrap keeps words whole and splits overlong ones") {
  auto lines = hg::wrap_text("the quick brown fox jumps", 10);
  CHECK_EQ(lines.size(), size_t(3));
  CHECK_EQ(lines[0], std::string("the quick"));
  CHECK_EQ(lines[1], std::string("brown fox"));
  CHECK_EQ(lines[2], std::string("jumps"));
  auto split = hg::wrap_text("abcdefghijklmno", 6);
  CHECK_EQ(split.size(), size_t(3));
  CHECK_EQ(split[2], std::string("mno"));
  auto paras = hg::wrap_text("a\n\nb", 10);
  CHECK_EQ(paras.size(), size_t(3));
  CHECK_EQ(paras[1], std::string());
}

TEST("canvas: drawing respects the row clip") {
  std::vector<uint16_t> px(10 * 10, 0);
  hg::Canvas c(px.data(), 10, 10, false);
  c.set_clip_rows(2, 4);
  c.fill_rect(0, 0, 10, 10, 0xFFFF);
  int lit = 0;
  for (int y = 0; y < 10; ++y)
    for (int x = 0; x < 10; ++x)
      if (px[static_cast<size_t>(y * 10 + x)]) {
        ++lit;
        CHECK(y >= 2 && y < 4);
      }
  CHECK_EQ(lit, 20);
}

TEST("canvas: a band canvas writes only the rows its framebuffer holds") {
  // A 10x10 canvas over a buffer that holds rows [4, 7), with a guard row on
  // either side: every primitive stays inside the rows it holds.
  constexpr int kBase = 4, kRows = 3;
  std::vector<uint16_t> px(10 * (kRows + 2), 0x1234);
  hg::Canvas c(px.data() + 10, 10, 10, false, 0, kBase, kRows);
  c.fill_rect(0, 0, 10, 10, 0xFFFF);
  for (int y = 0; y < 10; ++y) c.pixel(y, y, 0x0F0F);
  const uint8_t bits[1] = {0xFF};
  for (int y = 0; y < 10; ++y) c.bitmap1(0, y, 8, 1, bits, 0x00F0);
  c.text(0, 0, "Hermes", 2, 0x0F00);
  const std::vector<uint16_t> block(10 * 10, 0x0001);
  c.blit(0, 0, 10, 10, block.data());
  for (int x = 0; x < 10; ++x) {
    CHECK_EQ(px[static_cast<size_t>(x)], uint16_t(0x1234));
    CHECK_EQ(px[static_cast<size_t>((kRows + 1) * 10 + x)], uint16_t(0x1234));
  }
  // Row y lands at buffer row y - base, and the row clip still applies.
  std::vector<uint16_t> band(10 * kRows, 0);
  hg::Canvas b(band.data(), 10, 10, false, 0, kBase, kRows);
  b.set_clip_rows(5, 6);
  b.fill_rect(0, 0, 10, 10, 0xFFFF);
  b.pixel(3, 6, 0x0F0F);  // held, but outside the clip
  b.pixel(3, 5, 0x0F0F);
  for (int y = 0; y < kRows; ++y)
    for (int x = 0; x < 10; ++x) {
      const uint16_t want = y + kBase != 5 ? 0 : x == 3 ? 0x0F0F : 0xFFFF;
      CHECK_EQ(band[static_cast<size_t>(y * 10 + x)], want);
    }
}

TEST("vad: speech followed by silence ends the utterance") {
  hg::Vad vad;
  hg::Vad::Config cfg;
  vad.reset(cfg);
  std::vector<int16_t> quiet(320, 20), loud(320);
  for (size_t i = 0; i < loud.size(); ++i) loud[i] = static_cast<int16_t>((i / 8) % 2 ? 6000 : -6000);  // 1 kHz
  for (int i = 0; i < 10; ++i) CHECK(vad.feed(quiet.data(), quiet.size()) == hg::Vad::Result::Continue);
  for (int i = 0; i < 25; ++i) vad.feed(loud.data(), loud.size());
  CHECK(vad.heard_speech());
  hg::Vad::Result r = hg::Vad::Result::Continue;
  for (int i = 0; i < 60 && r == hg::Vad::Result::Continue; ++i) r = vad.feed(quiet.data(), quiet.size());
  CHECK(r == hg::Vad::Result::EndOfSpeech);
}

TEST("vad: a whistle above the voice band is neither speech nor silence broken") {
  // A StopWatch records a 10.4 kHz tone from its own electronics in bursts, about 300 RMS: as
  // loud as speech through that microphone, and above its speech floor of 180.
  const auto tone = [](double hz, double amplitude, std::vector<int16_t>& out, size_t at) {
    for (size_t i = 0; i < out.size(); ++i)
      out[i] = static_cast<int16_t>(out[i] + amplitude * std::sin(2 * 3.14159265358979 * hz * double(at + i) / 24000.0));
  };
  hg::Vad::Config cfg;
  cfg.sample_rate = 24000;
  cfg.min_threshold = 180;
  cfg.no_speech_ms = 2000;
  hg::Vad whistle;
  whistle.reset(cfg);
  hg::Vad::Result r = hg::Vad::Result::Continue;
  for (int i = 0; i < 200 && r == hg::Vad::Result::Continue; ++i) {
    std::vector<int16_t> block(320, 0);
    tone(10420, 430, block, size_t(i) * 320);
    r = whistle.feed(block.data(), block.size());
  }
  CHECK(r == hg::Vad::Result::NoSpeech);
  CHECK(!whistle.spoke());

  hg::Vad voice;  // a 300 Hz voice at the same level, with the whistle on top, is still heard
  voice.reset(cfg);
  for (int i = 0; i < 40; ++i) {
    std::vector<int16_t> block(320, 0);
    tone(300, 430, block, size_t(i) * 320);
    tone(10420, 430, block, size_t(i) * 320);
    voice.feed(block.data(), block.size());
  }
  CHECK(voice.spoke());
  r = hg::Vad::Result::Continue;  // ...and the whistle alone afterwards counts as the pause that ends it
  for (int i = 40; i < 200 && r == hg::Vad::Result::Continue; ++i) {
    std::vector<int16_t> block(320, 0);
    tone(10420, 430, block, size_t(i) * 320);
    r = voice.feed(block.data(), block.size());
  }
  CHECK(r == hg::Vad::Result::EndOfSpeech);
}

TEST("vad: blocks that are not whole milliseconds add up to the time they hold") {
  hg::Vad vad;
  hg::Vad::Config cfg;
  cfg.sample_rate = 24000;
  vad.reset(cfg);
  std::vector<int16_t> loud(320);  // 13.33 ms at 24 kHz
  for (size_t i = 0; i < loud.size(); ++i) loud[i] = static_cast<int16_t>((i / 12) % 2 ? 6000 : -6000);  // 1 kHz
  for (int i = 0; i < 15; ++i) vad.feed(loud.data(), loud.size());
  CHECK_EQ(vad.heard_ms(), 200u);  // 195 with each block cut to 13 ms
  CHECK(vad.spoke());
}

TEST("vad: silence alone gives up") {
  hg::Vad vad;
  hg::Vad::Config cfg;
  cfg.no_speech_ms = 1000;
  vad.reset(cfg);
  std::vector<int16_t> quiet(320, 10);
  hg::Vad::Result r = hg::Vad::Result::Continue;
  for (int i = 0; i < 100 && r == hg::Vad::Result::Continue; ++i) r = vad.feed(quiet.data(), quiet.size());
  CHECK(r == hg::Vad::Result::NoSpeech);
}

TEST("canvas: rgb565_blend respects endpoints, midpoint and stays channel-safe") {
  const uint16_t black = hg::rgb565(0, 0, 0);
  const uint16_t white = hg::rgb565(255, 255, 255);
  const uint16_t amber = hg::rgb565(245, 178, 72);
  CHECK_EQ(hg::rgb565_blend(black, amber, 0), black);
  CHECK_EQ(hg::rgb565_blend(black, amber, 255), amber);
  CHECK_EQ(hg::rgb565_blend(amber, white, 0), amber);
  CHECK_EQ(hg::rgb565_blend(amber, white, 255), white);
  const uint16_t mid = hg::rgb565_blend(black, white, 128);
  CHECK(mid != black && mid != white);
  const int r = (mid >> 11) & 31, g = (mid >> 5) & 63, b = mid & 31;
  CHECK(r >= 14 && r <= 17 && g >= 30 && g <= 34 && b >= 14 && b <= 17);
}

TEST("canvas: anti-aliased UI fonts, tabular numerals and banded rendering match full framebuffers") {
  // Display numerals share uniform tabular digit widths so clocks never jitter horizontally.
  for (hg::UiFont f : {hg::UiFont::DisplaySm, hg::UiFont::DisplayLg}) {
    const int w0 = hg::Canvas::text_ui_width("0", f);
    CHECK(w0 > 0);
    for (char d = '1'; d <= '9'; ++d) {
      std::string s(1, d);
      CHECK_EQ(hg::Canvas::text_ui_width(s, f), w0);
    }
    CHECK(hg::ui_font::has_all(f, "23:58"));
    CHECK(!hg::ui_font::has_all(f, "Hello"));
  }
  // Proportional UI wrapping and truncation respect pixel width budgets (including Latin-1).
  const auto wrapped = hg::wrap_text_ui("Hola, ¿cómo estás? Warm OLED typography", 110, hg::UiFont::Sm);
  CHECK(wrapped.size() >= 2);
  for (const auto& line : wrapped) CHECK(hg::Canvas::text_ui_width(line, hg::UiFont::Sm) <= 110);
  const std::string cut = hg::fit_ui("A very long settings description line", 90, hg::UiFont::Md);
  CHECK(hg::Canvas::text_ui_width(cut, hg::UiFont::Md) <= 90);
  CHECK(cut.size() >= 2 && cut.substr(cut.size() - 2) == "..");

  // Full framebuffer vs 12-row banded framebuffer must match pixel-for-pixel, byte-swapped too.
  constexpr int kW = 120, kH = 96, kBand = 12;
  for (bool swap : {false, true}) {
    auto draw_scene = [&](hg::Canvas& c) {
      c.fill_rect(0, 0, kW, kH, hg::rgb565(9, 9, 10));
      c.fill_round_rect(6, 6, 108, 40, 10, hg::rgb565(24, 23, 21));
      c.round_rect(6, 6, 108, 40, 10, hg::rgb565(46, 43, 39));
      c.fill_circle(24, 26, 11, hg::rgb565(245, 178, 72));
      c.ring(96, 26, 11, 2, hg::rgb565(74, 214, 146));
      c.text_ui(42, 16, "S\xC3\x81" "B 09", hg::UiFont::Md, hg::rgb565(242, 239, 234));
      c.text_ui(10, 52, "09:41", hg::UiFont::DisplaySm, hg::rgb565(242, 239, 234));
    };
    std::vector<uint16_t> full(kW * kH, 0);
    hg::Canvas cf(full.data(), kW, kH, swap);
    draw_scene(cf);

    std::vector<uint16_t> banded(kW * kH, 0);
    for (int y0 = 0; y0 < kH; y0 += kBand) {
      std::vector<uint16_t> win(kW * kBand, 0);
      hg::Canvas cb(win.data(), kW, kH, swap, 0, y0, kBand);
      draw_scene(cb);
      std::copy(win.begin(), win.end(), banded.begin() + static_cast<long>(y0 * kW));
    }
    CHECK(full == banded);
  }
}
