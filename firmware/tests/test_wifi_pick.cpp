#include <string>
#include <vector>

#include "check.hpp"
#include "wifi_pick.hpp"

namespace {
const std::vector<std::string> kSaved = {"Home", "Office", "Phone"};
}

TEST("wifi pick: with several saved networks a scan comes before every attempt") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  CHECK(p.should_scan());  // at start-up too
  p.connected();
  CHECK(p.should_scan());  // and after the link is lost
  p.failed();
  CHECK(p.should_scan());
}

TEST("wifi pick: one saved network never scans") {
  hg::WifiPick p;
  p.reset(1, 0);
  for (int i = 0; i < 5; ++i) p.failed();
  CHECK(!p.should_scan());
}

TEST("wifi pick: the first network in the list that the scan saw wins, however weak") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  CHECK_EQ(p.choose(kSaved, {{"Phone", -40}, {"Home", -80}, {"Office", -60}}), size_t(0));
  p.reset(kSaved.size());
  CHECK_EQ(p.choose(kSaved, {{"Neighbour", -30}, {"Phone", -40}, {"Office", -85}, {"Office", -90}}), size_t(1));
  CHECK_EQ(p.current(), size_t(1));
}

TEST("wifi pick: a network the scan did not see is never tried while another one is seen") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  for (int i = 0; i < 6; ++i) {
    CHECK_EQ(p.choose(kSaved, {{"Phone", -70}}), size_t(2));
    p.failed();
  }
}

TEST("wifi pick: a network that keeps failing is passed over while another is in range") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  const std::vector<hg::WifiPick::Seen> both = {{"Home", -40}, {"Phone", -80}};
  CHECK_EQ(p.choose(kSaved, both), size_t(0));
  p.failed();  // Home is in range but refuses us (a changed password)
  CHECK_EQ(p.choose(kSaved, both), size_t(0));
  p.failed();
  CHECK_EQ(p.choose(kSaved, both), size_t(2));
  p.failed();
  CHECK_EQ(p.choose(kSaved, both), size_t(2));
  p.failed();
  // Both in range have now failed twice: start them over, first network first.
  CHECK_EQ(p.choose(kSaved, both), size_t(0));
}

TEST("wifi pick: failures count against the network being joined, not the first one") {
  hg::WifiPick p;
  p.reset(kSaved.size(), 2);  // on Phone when the list was read again
  p.failed();
  p.failed();
  CHECK_EQ(p.choose(kSaved, {{"Home", -60}, {"Phone", -40}}), size_t(0));
  // Had they counted against Home, it would have been passed over. Now it fails itself:
  p.failed();
  p.failed();
  CHECK_EQ(p.choose(kSaved, {{"Home", -60}, {"Office", -70}, {"Phone", -40}}), size_t(1));
}

TEST("wifi pick: with no saved network in sight it tries each in turn, from the first") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  // A hidden network never shows in a scan: this is how it gets joined.
  for (size_t expect : {size_t(0), size_t(1), size_t(2), size_t(0), size_t(1)}) {
    CHECK_EQ(p.choose(kSaved, {{"Neighbour", -30}}), expect);
    p.failed();
  }
  // One comes into sight: it is next, and the turns start again after that.
  CHECK_EQ(p.choose(kSaved, {{"Phone", -60}}), size_t(2));
  p.connected();
  CHECK_EQ(p.choose(kSaved, {}), size_t(0));
}

TEST("wifi pick: failures out of sight don't hold a network back once it is seen") {
  hg::WifiPick p;
  p.reset(kSaved.size());
  for (int i = 0; i < 6; ++i) {  // twice round the list, nothing in range
    p.choose(kSaved, {});
    p.failed();
  }
  CHECK_EQ(p.choose(kSaved, {{"Home", -80}, {"Phone", -40}}), size_t(0));
}

TEST("wifi pick: on a network that isn't in the list, failures count against none") {
  hg::WifiPick p;
  p.reset(2);  // the network built into the firmware
  p.failed();
  p.failed();
  CHECK_EQ(p.choose({"Home", "Phone"}, {{"Phone", -40}, {"Home", -60}}), size_t(0));
}

TEST("wifi pick: a list that changed under it is not chosen from") {
  hg::WifiPick p;
  p.reset(2, 1);
  CHECK_EQ(p.choose(kSaved, {{"Home", -40}}), hg::WifiPick::kNone);
}
