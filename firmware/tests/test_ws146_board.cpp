#include "board.hpp"
#include "check.hpp"

TEST("1.46 enables the Bluetooth LE phone link") {
  const auto& board = hgp::board_config();
  CHECK(board.bluetooth);
}
