#include <string>
#include <vector>

#include "check.hpp"
#include "wifi_pick.hpp"

namespace {
const std::vector<std::string> kSaved = {"Home", "Office", "Phone"};
constexpr uint32_t kNow = 5000, kHour = 60 * 60 * 1000;
}

TEST("wifi pick: with several saved networks a scan comes before every attempt") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  CHECK(p.should_scan());  // at start-up too
  p.connected();
  CHECK(p.should_scan());  // and after the link is lost
  p.failed(kNow);
  CHECK(p.should_scan());
}

TEST("wifi pick: one saved network never scans") {
  hg::WifiPick p;
  p.reset(1, 0);
  for (int i = 0; i < 5; ++i) p.failed(kNow);
  CHECK(!p.should_scan());
}

TEST("wifi pick: the first network in the list that the scan saw wins, however weak") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  CHECK_EQ(p.choose(kSaved, {{"Phone", -40}, {"Home", -80}, {"Office", -60}}, kNow), size_t(0));
  p.reset(kSaved.size());
  CHECK_EQ(p.choose(kSaved, {{"Neighbour", -30}, {"Phone", -40}, {"Office", -85}, {"Office", -90}}, kNow), size_t(1));
  CHECK_EQ(p.current(), size_t(1));
}

TEST("wifi pick: a network the scan did not see is never tried while another one is seen") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  for (int i = 0; i < 6; ++i) {
    CHECK_EQ(p.choose(kSaved, {{"Phone", -70}}, kNow), size_t(2));
    p.failed(kNow);
  }
}

TEST("wifi pick: a network that keeps failing is passed over while another is in range") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  const std::vector<hg::WifiPick::Seen> both = {{"Home", -40}, {"Phone", -80}};
  CHECK_EQ(p.choose(kSaved, both, kNow), size_t(0));
  p.failed(kNow);  // Home is in range but refuses us (a changed password)
  CHECK_EQ(p.choose(kSaved, both, kNow), size_t(0));
  p.failed(kNow);
  CHECK_EQ(p.choose(kSaved, both, kNow), size_t(2));
  p.failed(kNow);
  CHECK_EQ(p.choose(kSaved, both, kNow), size_t(2));
  p.failed(kNow);
  // Both in range have now failed twice: start them over, first network first.
  CHECK_EQ(p.choose(kSaved, both, kNow), size_t(0));
}

TEST("wifi pick: failures count against the network being joined, not the first one") {
  hg::WifiPick p;
  p.reset(kSaved.size(), 2);  // on Phone when the list was read again
  p.failed(kNow);
  p.failed(kNow);
  CHECK_EQ(p.choose(kSaved, {{"Home", -60}, {"Phone", -40}}, kNow), size_t(0));
  // Had they counted against Home, it would have been passed over. Now it fails itself:
  p.failed(kNow);
  p.failed(kNow);
  CHECK_EQ(p.choose(kSaved, {{"Home", -60}, {"Office", -70}, {"Phone", -40}}, kNow), size_t(1));
}

TEST("wifi pick: with no saved network in sight it tries each in turn, from the first") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  // A hidden network never shows in a scan: this is how it gets joined.
  for (size_t expect : {size_t(0), size_t(1), size_t(2), size_t(0), size_t(1)}) {
    CHECK_EQ(p.choose(kSaved, {{"Neighbour", -30}}, kNow), expect);
    p.failed(kNow);
  }
  // One comes into sight: it is next, and the turns start again after that.
  CHECK_EQ(p.choose(kSaved, {{"Phone", -60}}, kNow), size_t(2));
  p.connected();
  CHECK_EQ(p.choose(kSaved, {}, kNow), size_t(0));
}

TEST("wifi pick: failures out of sight don't hold a network back once it is seen") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  for (int i = 0; i < 6; ++i) {  // twice round the list, nothing in range
    p.choose(kSaved, {}, kNow);
    p.failed(kNow);
  }
  CHECK_EQ(p.choose(kSaved, {{"Home", -80}, {"Phone", -40}}, kNow), size_t(0));
}

TEST("wifi pick: on a network that isn't in the list, failures count against none") {
  hg::WifiPick p;
  p.reset(2);  // the network built into the firmware
  p.failed(kNow);
  p.failed(kNow);
  CHECK_EQ(p.choose({"Home", "Phone"}, {{"Phone", -40}, {"Home", -60}}, kNow), size_t(0));
}

TEST("wifi pick: the only saved network is never passed over") {
  hg::WifiPick p;
  p.reset(1, 0);
  p.failed(kNow);
  p.failed(kNow);
  CHECK(!p.passed_over(0, kNow));
}

TEST("wifi pick: a list that changed under it is not chosen from") {
  hg::WifiPick p;
  p.reset(2, 1);
  CHECK_EQ(p.choose(kSaved, {{"Home", -40}}, kNow), hg::WifiPick::kNone);
}

TEST("wifi pick: a network is passed over for an hour, also after joining another one") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  const std::vector<hg::WifiPick::Seen> both = {{"Home", -40}, {"Phone", -60}};
  p.choose(kSaved, both, kNow);
  p.failed(kNow);
  p.failed(kNow);
  CHECK_EQ(p.choose(kSaved, both, kNow), size_t(2));
  p.connected();
  CHECK(p.passed_over(0, kNow + kHour - 1));
  CHECK_EQ(p.better(kSaved, both, kNow + kHour - 1), hg::WifiPick::kNone);
  CHECK_EQ(p.better(kSaved, both, kNow + kHour), size_t(0));
  CHECK_EQ(p.current(), size_t(2));  // still on Phone until it moves
}

TEST("wifi pick: a network that goes out of range gets a fresh chance when it is back") {
  hg::WifiPick p;
  p.reset(kSaved.size(), 0);
  p.pass_over(kNow);
  CHECK_EQ(p.choose(kSaved, {{"Home", -40}, {"Phone", -60}}, kNow), size_t(2));
  CHECK_EQ(p.better(kSaved, {{"Phone", -60}}, kNow), hg::WifiPick::kNone);
  CHECK_EQ(p.better(kSaved, {{"Home", -40}, {"Phone", -60}}, kNow), size_t(0));
}

TEST("wifi pick: it goes back only to an earlier network with a signal that will hold") {
  hg::WifiPick p;
  p.reset(kSaved.size(), 1);  // on Office
  CHECK_EQ(p.better(kSaved, {{"Phone", -30}, {"Office", -80}}, kNow), hg::WifiPick::kNone);
  CHECK_EQ(p.better(kSaved, {{"Home", -76}, {"Office", -80}}, kNow), hg::WifiPick::kNone);
  CHECK_EQ(p.better(kSaved, {{"Home", -76}, {"Home", -75}}, kNow), size_t(0));  // two access points
  p.reset(kSaved.size(), 0);  // already on the first
  CHECK_EQ(p.better(kSaved, {{"Home", -80}, {"Office", -30}}, kNow), hg::WifiPick::kNone);
  p.reset(kSaved.size());  // on a network that isn't in the list
  CHECK_EQ(p.better(kSaved, {{"Home", -40}}, kNow), hg::WifiPick::kNone);
}

TEST("wifi pick: a network asked for by name starts afresh, and after it fails the order decides again") {
  hg::WifiPick p;
  p.reset(kSaved.size(), 2);
  p.pass_over(kNow);
  CHECK(p.passed_over(2, kNow));
  p.ask(2);
  CHECK(!p.passed_over(2, kNow));
  CHECK_EQ(p.current(), size_t(2));
  p.failed(kNow);
  CHECK_EQ(p.choose(kSaved, {{"Home", -80}, {"Phone", -40}}, kNow), size_t(0));
  p.ask(7);  // not in the list
  CHECK_EQ(p.current(), hg::WifiPick::kNone);
}

TEST("wifi pick: leaving a network that leads nowhere needs another usable one in range") {
  hg::WifiPick p;
  p.reset(kSaved.size(), 0);
  CHECK_EQ(p.other(kSaved, {{"Home", -40}, {"Neighbour", -30}}, kNow), hg::WifiPick::kNone);
  CHECK_EQ(p.other(kSaved, {{"Home", -40}, {"Phone", -85}}, kNow), size_t(2));
  p.pass_over(kNow);
  p.take(2);
  CHECK_EQ(p.other(kSaved, {{"Home", -40}, {"Phone", -85}}, kNow), hg::WifiPick::kNone);  // Home was no use either
  CHECK_EQ(p.other(kSaved, {{"Home", -40}, {"Phone", -85}}, kNow, true), size_t(0));  // but gets another chance
  CHECK_EQ(p.other(kSaved, {{"Home", -40}, {"Office", -85}}, kNow, true), size_t(1));  // after an unused one
  CHECK_EQ(p.other(kSaved, {{"Phone", -40}}, kNow, true), hg::WifiPick::kNone);
}
