#include <map>
#include <string>

#include "check.hpp"
#include "hg/console_args.hpp"
#include "hg/json.hpp"
#include "hg/wifi_networks.hpp"

namespace {

struct MemoryStorage : hg::Storage {
  std::map<std::string, std::string> kv;
  bool full = false;
  int fail_at = -1;           // the write or erase that fails, counted from 0; -1: none
  bool stays_broken = false;  // ...and every one after it
  bool fails() {
    if (fail_at < 0) return false;
    if (fail_at == 0) {
      if (!stays_broken) fail_at = -1;
      return true;
    }
    --fail_at;
    return false;
  }
  std::optional<std::string> get(std::string_view key) override {
    auto it = kv.find(std::string(key));
    if (it == kv.end()) return std::nullopt;
    return it->second;
  }
  bool set(std::string_view key, std::string_view value) override {
    if (full || fails()) return false;
    kv[std::string(key)] = std::string(value);
    return true;
  }
  void erase(std::string_view key) override { kv.erase(std::string(key)); }
  bool erase_checked(std::string_view key) override {
    if (fails()) return false;
    erase(key);
    return true;
  }
};

std::string names(const hg::WifiNetworks& n) {
  std::string out;
  for (const auto& w : n.all()) out += (out.empty() ? "" : ",") + w.ssid + (w.tested ? "*" : "");
  return out;
}

}  // namespace

TEST("wifi networks: the one network from before the list is kept, tested") {
  MemoryStorage s;
  s.kv = {{"wifi_ssid", "Home"}, {"wifi_pass", "password1"}};
  auto n = hg::WifiNetworks::load(s);
  CHECK(n.dirty());
  CHECK_EQ(names(n), std::string("Home*"));
  CHECK_EQ(n.all()[0].password, std::string("password1"));
  CHECK(n.save(s));
  CHECK(!hg::WifiNetworks::load(s).dirty());
}

TEST("wifi networks: nothing saved loads empty and writes nothing") {
  MemoryStorage s;
  auto n = hg::WifiNetworks::load(s);
  CHECK(n.empty());
  CHECK(!n.dirty());
}

TEST("wifi networks: the first network is mirrored into wifi_ssid and wifi_pass") {
  MemoryStorage s;
  hg::WifiNetworks n;
  CHECK(n.add("Home", "password1") == hg::WifiNetworks::Added::Added);
  CHECK(n.add("Phone", "") == hg::WifiNetworks::Added::Added);
  CHECK(n.save(s));
  CHECK_EQ(s.kv["wifi_ssid"], std::string("Home"));
  CHECK_EQ(s.kv["wifi_pass"], std::string("password1"));
  CHECK(n.move_first("Phone"));
  CHECK(n.save(s));
  CHECK_EQ(s.kv["wifi_ssid"], std::string("Phone"));
  CHECK(!s.kv.count("wifi_pass"));  // open network
  CHECK(n.forget("Phone") && n.forget("Home"));
  CHECK(n.save(s));
  CHECK(!s.kv.count("wifi_ssid"));
  CHECK_EQ(names(hg::WifiNetworks::load(s)), std::string(""));
}

TEST("wifi networks: set wifi_ssid puts a network first and keeps the others") {
  MemoryStorage s;
  hg::WifiNetworks n;
  n.add("Home", "password1");
  n.add("Office", "password2");
  CHECK(n.joined("Home"));
  n.save(s);
  s.kv["wifi_ssid"] = "Cafe";  // old firmware, or `set wifi_ssid`, then `set wifi_pass`
  s.kv["wifi_pass"] = "password3";
  auto loaded = hg::WifiNetworks::load(s);
  CHECK(loaded.dirty());
  CHECK_EQ(names(loaded), std::string("Cafe,Home*,Office"));
  // A saved network named again keeps its tested mark only with the same password.
  s.kv["wifi_ssid"] = "Home";
  s.kv["wifi_pass"] = "password1";
  CHECK_EQ(names(hg::WifiNetworks::load(s)), std::string("Home*,Office"));
  s.kv["wifi_pass"] = "changed!";
  CHECK_EQ(names(hg::WifiNetworks::load(s)), std::string("Home,Office"));
}

TEST("wifi networks: erasing wifi_ssid forgets the first network") {
  MemoryStorage s;
  hg::WifiNetworks n;
  n.add("Home", "password1");
  n.add("Office", "password2");
  n.save(s);
  s.kv.erase("wifi_ssid");
  auto loaded = hg::WifiNetworks::load(s);
  CHECK(loaded.dirty());
  CHECK_EQ(names(loaded), std::string("Office"));
  loaded.save(s);
  CHECK_EQ(s.kv["wifi_ssid"], std::string("Office"));
  CHECK_EQ(names(hg::WifiNetworks::load(s)), std::string("Office"));
}

TEST("wifi networks: a damaged list falls back to the mirrored first network") {
  MemoryStorage s;
  s.kv = {{"wifi_nets", "[{\"ssid\":"}, {"wifi_ssid", "Home"}, {"wifi_pass", "password1"}};
  CHECK_EQ(names(hg::WifiNetworks::load(s)), std::string("Home"));
  s.kv["wifi_nets"] = R"([{"ssid":"Home","pass":"password1"},{"ssid":""},{"ssid":"Home"},7,{"ssid":"Office"}])";
  CHECK_EQ(names(hg::WifiNetworks::load(s)), std::string("Home,Office"));
}

TEST("wifi networks: at most five, and a sixth is refused") {
  hg::WifiNetworks n;
  for (int i = 0; i < 5; ++i) CHECK(n.add("Net" + std::to_string(i), "") == hg::WifiNetworks::Added::Added);
  CHECK(n.add("Net5", "") == hg::WifiNetworks::Added::Full);
  CHECK_EQ(n.size(), size_t(5));
  // Saving again with a new password updates in place and needs a new test.
  n.joined("Net3");
  CHECK(n.add("Net3", "password9") == hg::WifiNetworks::Added::Updated);
  CHECK_EQ(names(n), std::string("Net0,Net1,Net2,Net3,Net4"));
  CHECK(n.add("Net3", "password9") == hg::WifiNetworks::Added::Unchanged);
  // The setup page's network goes first even when the list is full; the last one drops.
  n.put_first("Setup", "password8", true);
  CHECK_EQ(names(n), std::string("Setup*,Net0,Net1,Net2,Net3"));
}

TEST("wifi networks: joining marks a network tested and leaves the order alone") {
  hg::WifiNetworks n;
  n.add("Home", "password1");
  n.add("Phone", "password2");
  CHECK(n.joined("Phone"));
  CHECK_EQ(names(n), std::string("Home,Phone*"));
  CHECK(!n.joined("Phone"));  // nothing to save on the next reconnect
  CHECK(!n.joined("Elsewhere"));
}

TEST("wifi networks: a network moves to any position, and the first one is mirrored") {
  MemoryStorage s;
  hg::WifiNetworks n;
  for (const char* ssid : {"A", "B", "C", "D"}) n.add(ssid, std::string("password-") + ssid);
  CHECK(n.move("D", 0));
  CHECK_EQ(names(n), std::string("D,A,B,C"));
  CHECK(n.move("D", 2));
  CHECK_EQ(names(n), std::string("A,B,D,C"));
  CHECK(n.move("A", 3));
  CHECK_EQ(names(n), std::string("B,D,C,A"));
  CHECK(n.move("C", 2));  // already there
  CHECK_EQ(names(n), std::string("B,D,C,A"));
  CHECK(!n.move("C", 4));
  CHECK(!n.move("Elsewhere", 0));
  CHECK_EQ(names(n), std::string("B,D,C,A"));
  CHECK(n.save(s));
  CHECK_EQ(s.kv["wifi_ssid"], std::string("B"));
  CHECK_EQ(s.kv["wifi_pass"], std::string("password-B"));
  CHECK_EQ(names(hg::WifiNetworks::load(s)), std::string("B,D,C,A"));
}

TEST("wifi networks: a list written by 0.7.0 loads as it is, in its order") {
  MemoryStorage s;
  s.kv = {{"wifi_nets", R"([{"ssid":"Phone","pass":"password2","tested":true},{"ssid":"Home","pass":"password1","tested":true}])"},
          {"wifi_ssid", "Phone"}, {"wifi_pass", "password2"}};
  auto n = hg::WifiNetworks::load(s);
  CHECK(!n.dirty());
  CHECK_EQ(names(n), std::string("Phone*,Home*"));
}

TEST("wifi networks: a save that fails at any write keeps the old names with their passwords") {
  // 0: the undo record, then the list, the name, the password, and the undo record's erase.
  for (int fail_at = 0; fail_at < 5; ++fail_at) {
    for (bool stays_broken : {false, true}) {
      MemoryStorage s;
      hg::WifiNetworks before;
      before.add("Home", "password1");
      before.add("Phone", "password2");
      CHECK(before.save(s));
      auto n = hg::WifiNetworks::load(s);
      CHECK(n.move("Phone", 0));
      s.fail_at = fail_at;
      s.stays_broken = stays_broken;
      CHECK(!n.save(s));
      const auto kept = hg::WifiNetworks::load(s);
      CHECK_EQ(names(kept), std::string("Home,Phone"));
      CHECK_EQ(kept.all()[0].password, std::string("password1"));
      CHECK_EQ(kept.all()[1].password, std::string("password2"));
      s.fail_at = -1;
      s.stays_broken = false;
      CHECK(n.save(s));  // storage is back: the same edit saves
      CHECK_EQ(names(hg::WifiNetworks::load(s)), std::string("Phone,Home"));
      CHECK(!s.kv.count("wifi_undo"));
    }
  }
}

TEST("wifi networks: a list that can't be saved leaves the mirror alone") {
  MemoryStorage s;
  s.kv = {{"wifi_ssid", "Home"}};
  hg::WifiNetworks n;
  n.add("Other", "");
  s.full = true;
  CHECK(!n.save(s));
  CHECK_EQ(s.kv["wifi_ssid"], std::string("Home"));
}

TEST("wifi networks: names and passwords follow the setup page's rules") {
  CHECK(hg::wifi_network_error("Home", "").empty());
  CHECK(hg::wifi_network_error("Home", "12345678").empty());
  CHECK(hg::wifi_network_error("Home", std::string(64, 'a')).empty());
  CHECK(!hg::wifi_network_error("", "12345678").empty());
  CHECK(!hg::wifi_network_error(std::string(33, 'n'), "").empty());
  CHECK(!hg::wifi_network_error("Home", "short").empty());
  CHECK(!hg::wifi_network_error("Home", std::string(64, 'z')).empty());
  CHECK(!hg::wifi_network_error("Home", "tab\tin password").empty());
}

TEST("console args: split like ESP-IDF's console, and quote_arg round-trips") {
  using V = std::vector<std::string>;
  CHECK(hg::split_args("add  Home   secret") == V({"add", "Home", "secret"}));
  CHECK(hg::split_args(R"(add "My Home" "pass word")") == V({"add", "My Home", "pass word"}));
  CHECK(hg::split_args(R"(add "" a\ b\"c d\\e)") == V({"add", "", "a b\"c", "d\\e"}));
  CHECK(hg::split_args(R"(x"y" "a"b)") == V({"x\"y\"", "a", "b"}));
  CHECK(hg::split_args(R"("unterminated)") == V({"unterminated"}));
  for (std::string value : {"", "plain", "two  spaces", R"(q"u\o"te\)", " edge "})
    CHECK(hg::split_args(hg::quote_arg(value)) == V({value}));
}
