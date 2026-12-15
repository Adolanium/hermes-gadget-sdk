#pragma once

namespace hgp {

inline constexpr unsigned kBoardTagPrefixSize = 8;

// The name points into the image's NUL-terminated OTA identity tag.
const char* board_name();

}  // namespace hgp
