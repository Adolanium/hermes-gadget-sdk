#include "board.hpp"
#include "check.hpp"

TEST("1.46 enables and calibrates the QMI8658 accelerometer") {
  const auto& board = hgp::board_config();
  CHECK(board.imu.enabled);
  CHECK(board.imu.chip == hgp::ImuChip::Qmi8658);
  CHECK_EQ(board.imu.addr, 0x6BU);
  CHECK_EQ(board.imu.x_from, 1);
  CHECK_EQ(board.imu.y_from, 0);
  CHECK_EQ(board.imu.z_from, 2);
  CHECK_EQ(board.imu.x_sign, 1);
  CHECK_EQ(board.imu.y_sign, 1);
  CHECK_EQ(board.imu.z_sign, -1);
}