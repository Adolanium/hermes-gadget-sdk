#include <functional>
#include <map>
#include <string>
#include <vector>

#include "check.hpp"
#include "wifi_pick.hpp"
#include "wifi_return.hpp"

namespace {
constexpr uint32_t kMinute = 60 * 1000, kHour = 60 * kMinute;

int looks(hg::WifiReturn& r, uint32_t from, uint32_t ms, bool on_battery, const std::vector<uint32_t>& uses) {
  int count = 0;
  uint32_t used = from;
  size_t next = 0;
  for (uint32_t t = from; t - from < ms; t += 1000) {
    while (next < uses.size() && from + uses[next] <= t) used = from + uses[next++];
    if (!r.due(t, on_battery, used)) continue;
    ++count;
    r.looked(t);
  }
  return count;
}
}  // namespace

TEST("wifi return: unused on battery it never looks, plugged in every five minutes") {
  hg::WifiReturn r;
  r.looked(5000);
  CHECK_EQ(looks(r, 5000, 24 * kHour, true, {}), 0);
  r.looked(5000);
  CHECK_EQ(looks(r, 5000, kHour, false, {}), 11);
}

TEST("wifi return: on battery it looks once after a use, a minute later") {
  hg::WifiReturn r;
  r.looked(0);
  const uint32_t used = 20 * kMinute;
  CHECK(!r.due(used + 59000, true, used));
  CHECK(r.due(used + 60000, true, used));
  r.looked(used + 60000);
  CHECK(!r.due(used + 5 * kHour, true, used));
}

TEST("wifi return: several uses in five minutes make one look, and none is lost") {
  hg::WifiReturn r;
  r.looked(0);
  CHECK_EQ(looks(r, 0, 2 * kHour, true, {10 * kMinute, 11 * kMinute, 12 * kMinute}), 1);
  // Used just after a look: the next one waits its five minutes, then comes.
  r.looked(0);
  CHECK(!r.due(3 * kMinute, true, kMinute));
  CHECK(r.due(5 * kMinute, true, kMinute));
}

TEST("wifi return: unplugging or plugging in changes the rule at once") {
  hg::WifiReturn r;
  r.looked(0);
  CHECK(!r.due(kHour, true, 0));
  CHECK(r.due(kHour, false, 0));
}

TEST("wifi return: the clock wrapping round doesn't start a look") {
  hg::WifiReturn r;
  const uint32_t near_end = 0xFFFFFFFFu - kMinute;
  r.looked(near_end);
  CHECK(!r.due(near_end + 2 * kMinute, false, near_end));
  CHECK(r.due(near_end + 5 * kMinute, false, near_end));
  CHECK(r.due(near_end + 6 * kMinute, true, near_end + 4 * kMinute));
}

TEST("wifi reach: two minutes without Hermes, and the screen says so after 15 seconds") {
  hg::WifiReach r;
  r.joined(1000);
  r.tick(1000 + 14000, false, false);
  CHECK_EQ(r.says(1000 + 14000), hg::WifiReach::kQuiet);
  CHECK_EQ(r.says(1000 + 15000), 105);
  CHECK_EQ(r.says(1000 + 119500), 1);
  CHECK(!r.due(1000 + 119999));
  CHECK(r.due(1000 + 120000));
  r.alone(1000 + 120000);  // nothing else in range: it stays, and looks again in half an hour
  CHECK_EQ(r.says(1000 + 121000), hg::WifiReach::kAlone);
  CHECK(!r.due(1000 + 120000 + 29 * kMinute));
  CHECK(r.due(1000 + 120000 + 30 * kMinute));
}

TEST("wifi return: never within a minute of a use, plugged in too") {
  hg::WifiReturn r;
  r.looked(0);
  CHECK(!r.due(kHour, false, kHour - 59000));
  CHECK(r.due(kHour + 1000, false, kHour - 59000));
}

TEST("wifi reach: a look that couldn't choose isn't 'no other network', and comes again soon") {
  hg::WifiReach r;
  r.joined(0);
  CHECK(r.due(2 * kMinute));
  r.later(2 * kMinute);
  CHECK(!r.again());
  CHECK_EQ(r.says(2 * kMinute), 15);
  CHECK(!r.due(2 * kMinute + 14000));
  CHECK(r.due(2 * kMinute + 15000));
  r.alone(3 * kMinute);
  CHECK(r.again());
  r.later(33 * kMinute);
  CHECK_EQ(r.says(33 * kMinute), hg::WifiReach::kAlone);
  CHECK(r.due(33 * kMinute + 15000));
}

TEST("wifi reach: a network that led to Hermes once is never left for a Hermes that stopped") {
  hg::WifiReach r;
  r.joined(0);
  r.tick(5000, true, false);
  r.tick(10 * kHour, false, false);
  CHECK(!r.due(10 * kHour));
  CHECK_EQ(r.says(10 * kHour), hg::WifiReach::kQuiet);
  r.joined(11 * kHour);  // a new join starts over
  CHECK(r.due(11 * kHour + 2 * kMinute));
}

TEST("wifi reach: time in phone setup, a turn or on the phone relay doesn't count") {
  hg::WifiReach r;
  r.joined(0);
  r.tick(kMinute, false, false);
  for (uint32_t t = kMinute; t <= 11 * kMinute; t += 1000) r.tick(t, false, true);
  CHECK(!r.due(11 * kMinute + 59000));
  CHECK(r.due(12 * kMinute));
}

// The rules together, second by second, wired as port_wifi.cpp wires them. Rough
// timings: a scan or a join takes 3 s, a refused join 4 s.
namespace {
struct Ap {
  int8_t rssi;
  bool joins, hermes;
};
using World = std::map<std::string, Ap>;
const std::vector<std::string> kOrder = {"Home", "Work", "Phone"};

struct Trip {
  std::string joins;  // "Home,Phone,"
  int joined = 0, scans_connected = 0, tried_unseen = 0;
  uint32_t online_s = 0;
};

Trip travel(const std::function<World(uint32_t)>& world, uint32_t hours, bool on_battery = false,
            std::vector<uint32_t> uses = {}) {
  hg::WifiPick pick;
  hg::WifiReturn back;
  hg::WifiReach reach;
  Trip trip;
  bool up = false;
  uint32_t used = 0;
  size_t next_use = 0;
  pick.reset(kOrder.size());
  auto scan = [&](uint32_t t) {
    std::vector<hg::WifiPick::Seen> seen;
    for (const auto& s : kOrder) {
      const World w = world(t);
      if (w.count(s)) seen.push_back({s, w.at(s).rssi});
    }
    return seen;
  };
  auto join = [&](size_t index, uint32_t& t) {  // true once connected
    const World w = world(t);
    const bool in_sight = w.count(kOrder[index]) > 0;
    if (!in_sight) ++trip.tried_unseen;
    if (!in_sight || !w.at(kOrder[index]).joins) {
      t += 4;
      pick.failed(t * 1000);
      return false;
    }
    t += 3;
    pick.connected();
    back.looked(t * 1000);
    reach.joined(t * 1000);
    trip.joins += kOrder[index] + ",";
    ++trip.joined;
    return true;
  };
  for (uint32_t t = 0; t < hours * 3600;) {
    while (next_use < uses.size() && uses[next_use] <= t) used = uses[next_use++] * 1000;
    const uint32_t ms = t * 1000;
    const World w = world(t);
    if (up && !w.count(kOrder[pick.current()])) {
      up = false;  // the link is lost
      t += 3;
      continue;
    }
    if (!up) {
      t += 3;
      const auto seen = scan(t);
      const size_t index = pick.choose(kOrder, seen, t * 1000);
      if (seen.empty()) {  // nothing in sight: a try that can't work, then the wait
        t += 7;
        continue;
      }
      up = join(index, t);
      continue;
    }
    const bool hermes = w.at(kOrder[pick.current()]).hermes;
    if (hermes) ++trip.online_s;
    reach.tick(ms, hermes, false);
    size_t next = hg::WifiPick::kNone;
    if (reach.due(ms)) {
      ++trip.scans_connected;
      next = pick.other(kOrder, scan(t), ms, reach.again());
      if (next == hg::WifiPick::kNone) reach.alone(ms);
      else pick.pass_over(ms);
    } else if (pick.current() > 0 && back.due(ms, on_battery, used)) {
      ++trip.scans_connected;
      next = pick.better(kOrder, scan(t), ms);
      back.looked(ms);
    }
    if (next != hg::WifiPick::kNone) {
      pick.take(next);
      up = join(next, t);
      continue;
    }
    ++t;
  }
  CHECK_EQ(trip.tried_unseen, 0);
  return trip;
}

constexpr Ap kGood = {-55, true, true};
bool online(const Trip& t, uint32_t hours, double percent) { return t.online_s >= hours * 36 * percent; }

// At home until 8 and from 18, at work from 9 to 17, a phone hotspot always on.
World day(uint32_t t) {
  World w = {{"Phone", kGood}};
  if (t < 8 * 3600 || t >= 18 * 3600) w["Home"] = kGood;
  if (t >= 9 * 3600 && t < 17 * 3600) w["Work"] = kGood;
  return w;
}
}  // namespace

TEST("wifi trip: a day follows the order, plugged in and on battery") {
  Trip t = travel(day, 24);
  CHECK_EQ(t.joins, std::string("Home,Phone,Work,Phone,Home,"));
  CHECK(online(t, 24, 99.5));
  // On battery, used now and then. Work and home are found again after the next use.
  t = travel(day, 24, true, {30600, 33120, 36000, 39600, 43200, 50400, 57600, 62280, 66240, 68400, 75600});
  CHECK_EQ(t.joins, std::string("Home,Phone,Work,Phone,Home,"));
  CHECK(online(t, 24, 99.5));
  CHECK(t.scans_connected <= 11);  // at most one for each use, and none on Home
}

TEST("wifi trip: on battery and unused, a day on the hotspot scans nothing") {
  CHECK_EQ(travel([](uint32_t) { return World{{"Phone", kGood}}; }, 24, true).scans_connected, 0);
  CHECK_EQ(travel([](uint32_t) { return World{{"Home", kGood}, {"Phone", kGood}}; }, 24).scans_connected, 0);
}

TEST("wifi trip: a wrong password on the first network costs two tries an hour") {
  const Trip t = travel([](uint32_t) { return World{{"Home", {-55, false, false}}, {"Phone", kGood}}; }, 8);
  CHECK_EQ(t.joins.find("Home"), std::string::npos);
  CHECK(t.joined <= 9);
  CHECK(online(t, 8, 99));
}

TEST("wifi trip: a login page is left for the hotspot, and tried again each hour") {
  const Trip t = travel([](uint32_t) { return World{{"Work", {-55, true, false}}, {"Phone", kGood}}; }, 8);
  CHECK(t.joins.rfind("Work,Phone,", 0) == 0);
  CHECK(t.joined <= 18);
  CHECK(online(t, 8, 95));
}

TEST("wifi trip: Hermes down from the start doesn't make it wander") {
  const Trip t = travel([](uint32_t s) {
    const Ap ap = {-55, true, s >= 1800};
    return World{{"Home", ap}, {"Phone", ap}};
  }, 4);
  CHECK(t.joined <= 4);
  CHECK(online(t, 4, 85));
}

TEST("wifi trip: a Hermes only the first network leads to is found again within half an hour") {
  const Trip t = travel([](uint32_t s) {  // Hermes starts five minutes after the device
    return World{{"Home", {-55, true, s >= 300}}, {"Phone", {-55, true, false}}};
  }, 4);
  CHECK_EQ(t.joins, std::string("Home,Phone,Home,"));
  CHECK(t.online_s >= 4 * 3600 - 35 * 60);
}

TEST("wifi trip: Hermes stopping for half an hour changes nothing") {
  const Trip t = travel([](uint32_t s) {
    const Ap ap = {-55, true, s < 3600 || s >= 5400};
    return World{{"Home", ap}, {"Phone", ap}};
  }, 4);
  CHECK_EQ(t.joins, std::string("Home,"));
}

TEST("wifi trip: at the edge of the first network's range it settles on the hotspot") {
  const Trip t = travel([](uint32_t s) {
    World w = {{"Phone", kGood}};
    if (s % 180 < 120) w["Home"] = {-88, true, true};
    return w;
  }, 4);
  CHECK_EQ(t.joins, std::string("Home,Phone,"));
  CHECK(online(t, 4, 99));
}

TEST("wifi trip: a router that restarts gets the device back") {
  const Trip t = travel([](uint32_t s) {
    World w = {{"Phone", kGood}};
    if (s < 3600 || s >= 3780) w["Home"] = kGood;
    return w;
  }, 4);
  CHECK_EQ(t.joins, std::string("Home,Phone,Home,"));
  CHECK(online(t, 4, 99));
}
