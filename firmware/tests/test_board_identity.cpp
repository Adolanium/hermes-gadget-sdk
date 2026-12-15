#include <string_view>

#include "board.hpp"
#include "check.hpp"
#include "sdkconfig.h"

TEST("The runtime board identity points into the static OTA tag") {
  constexpr std::string_view expected =
      CONFIG_HG_BOARD_NAME[0] ? CONFIG_HG_BOARD_NAME : CONFIG_ESP_BOARD_NAME;
  const std::string_view name(hgp::board_name());
  CHECK(name == expected);
  CHECK(std::string_view(name.data() - 8, 8) == "HGBOARD=");
}
