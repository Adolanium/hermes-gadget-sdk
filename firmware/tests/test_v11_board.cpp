#include <string>
#include "board.hpp"
#include "check.hpp"

TEST("Cardputer v1.1: no I2C codec, right PDM slot on 46 and shared clock on 43") {
  const auto& b = hgp::board_config();
  CHECK_EQ(std::string(b.name), "cardputer-v11");
  CHECK_EQ(std::string(hgp::board_tag()), "HGBOARD=cardputer-v11");
  CHECK(b.i2c.sda < 0 && b.i2c.scl < 0 && !b.codec.enabled);
  CHECK(b.mic.enabled && b.mic.pdm && b.mic.right);
  CHECK_EQ(b.mic.sck, 43);
  CHECK_EQ(b.mic.sd, 46);
  CHECK(b.speaker.enabled);
  CHECK_EQ(b.speaker.ws, b.mic.sck);
  CHECK_EQ(b.speaker.bclk, 41);
  CHECK_EQ(b.speaker.dout, 42);
  CHECK_EQ(b.buttons.talk, 0);
  CHECK_EQ(b.lcd.frame_rows, 32);
}
