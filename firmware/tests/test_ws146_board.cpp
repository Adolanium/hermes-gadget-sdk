#include "board.hpp"
#include "check.hpp"

TEST("1.46 routes its microSD on one-bit SDIO") {
  const auto& board = hgp::board_config();
  CHECK(board.sd.enabled);
  CHECK_EQ(board.sd.width, 1);
  CHECK_EQ(board.sd.clk, 14);
  CHECK_EQ(board.sd.cmd, 17);
  CHECK_EQ(board.sd.d0, 16);
  CHECK_EQ(board.sd.d1, -1);
  CHECK_EQ(board.sd.d2, -1);
  CHECK_EQ(board.sd.d3, -1);
}
