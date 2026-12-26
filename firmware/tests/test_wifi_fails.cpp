// Why the last try to join each network failed (firmware/drivers/wifi_fails.hpp).
#include <string>

#include "check.hpp"
#include "wifi_fails.hpp"

TEST("wifi fails: each network keeps its own last failure until it joins") {
  hg::WifiFails f;
  CHECK(f.of("Home") == nullptr);
  f.failed("Home", "reason 202 auth failed", 1000);
  f.failed("Phone", "reason 201 no AP found", 2000);
  f.failed("Home", "reason 15 4-way handshake timeout", 9000);
  CHECK(f.of("Home") && f.of("Phone"));
  if (!f.of("Home") || !f.of("Phone")) return;
  CHECK_EQ(f.of("Home")->why, std::string("reason 15 4-way handshake timeout"));
  CHECK_EQ(f.of("Home")->at, uint32_t(9000));
  CHECK_EQ(f.of("Phone")->why, std::string("reason 201 no AP found"));
  f.joined("Home");
  CHECK(f.of("Home") == nullptr);
  CHECK(f.of("Phone") != nullptr);
}

TEST("wifi fails: names that come and go don't pile up; the oldest failure goes") {
  hg::WifiFails f;
  for (int i = 0; i < 20; ++i) f.failed("net" + std::to_string(i), "no answer", static_cast<uint32_t>(i));
  CHECK(f.of("net14") == nullptr);
  for (int i = 15; i < 20; ++i) CHECK(f.of("net" + std::to_string(i)) != nullptr);
}

TEST("wifi fails: a reason reads as in the log, by number alone when it has no name") {
  CHECK_EQ(hg::WifiFails::reason(202), std::string("reason 202 auth failed"));
  CHECK_EQ(hg::WifiFails::reason(211), std::string("reason 211"));
}
