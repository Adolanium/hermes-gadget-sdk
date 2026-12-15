#include "board.hpp"

#include <array>
#include <string_view>

#include "sdkconfig.h"

namespace hgp {
namespace {

constexpr std::string_view kPrefix = "HGBOARD=";
constexpr std::string_view kName =
    CONFIG_HG_BOARD_NAME[0] ? CONFIG_HG_BOARD_NAME : CONFIG_ESP_BOARD_NAME;
static_assert(kPrefix.size() == kBoardTagPrefixSize);
static_assert(!kName.empty() && kName.size() < 64);

// Keep a single complete tag in flash. The runtime name and the OTA scanner
// both refer into this array, which also keeps its section in the linked image.
static constexpr auto kBoardTag __attribute__((used)) = [] {
  std::array<char, kPrefix.size() + kName.size() + 1> tag{};
  size_t next = 0;
  for (char c : kPrefix) tag[next++] = c;
  for (char c : kName) tag[next++] = c;
  return tag;
}();

}  // namespace

const char* board_name() {
  return kBoardTag.data() + kBoardTagPrefixSize;
}

}  // namespace hgp
