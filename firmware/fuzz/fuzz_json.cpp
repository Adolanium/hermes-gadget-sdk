// The JSON parser on arbitrary bytes, and the serializer on whatever the parser accepted.
#include <cstdint>
#include <string>
#include <string_view>

#include "fuzz.hpp"
#include "hg/json.hpp"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  const std::string_view text(reinterpret_cast<const char*>(data), size);
  hg::json::Value value;
  std::string error;
  if (!hg::json::parse(text, value, &error)) {
    FUZZ_CHECK(!error.empty());
    return 0;
  }
  // What the device writes it can read back, with the same shape. (Not the same digits: numbers
  // are written with 15.)
  hg::json::Value again;
  FUZZ_CHECK(hg::json::parse(value.dump(), again));
  FUZZ_CHECK(again.type() == value.type());
  FUZZ_CHECK(again.size() == value.size());
  (void)value.as_int();
  return 0;
}
