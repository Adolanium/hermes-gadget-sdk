#include "board.hpp"
#include "check.hpp"

TEST("1.46 routes the panel tearing-effect output") {
  const auto& board = hgp::board_config();
  CHECK_EQ(board.lcd.te_gpio, 18);
}
