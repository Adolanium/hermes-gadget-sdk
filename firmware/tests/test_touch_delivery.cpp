#include "touch_delivery.hpp"

#include <string>

#include "check.hpp"

namespace {
struct Sample {
  bool touching;
  int x;
};

// The app's queue: `sent` lists what it took, "d<x>" for a finger down and "u" for a lift.
struct Queue {
  bool full = false;
  std::string sent;
  bool operator()(const Sample& s) {
    if (full) return false;
    sent += s.touching ? "d" + std::to_string(s.x) + " " : "u ";
    return true;
  }
};
}  // namespace

TEST("touch delivery: a lift refused by a full queue goes before the next touch, so two taps stay two") {
  hg::TouchDelivery<Sample> d;
  Queue q;
  d.offer({true, 1});
  d.flush(q);
  q.full = true;
  d.offer({false, 0});
  d.flush(q);
  d.offer({true, 2});  // the next tap, before the lift got through
  d.flush(q);
  q.full = false;
  d.flush(q);
  d.offer({false, 0});
  d.flush(q);
  CHECK_EQ(q.sent, std::string("d1 u d2 u "));
}

TEST("touch delivery: a refused lift is retried without a new report, and sent once") {
  hg::TouchDelivery<Sample> d;
  Queue q;
  d.offer({true, 1});
  d.flush(q);
  q.full = true;
  d.offer({false, 0});
  d.flush(q);
  q.full = false;
  d.flush(q);
  d.offer({false, 0});  // the idle controller's "no points"
  d.flush(q);
  CHECK_EQ(q.sent, std::string("d1 u "));
}

TEST("touch delivery: a tap that came and went while the queue was full leaves no finger down") {
  hg::TouchDelivery<Sample> d;
  Queue q;
  d.offer({true, 1});
  d.flush(q);
  q.full = true;
  d.offer({false, 0});
  d.flush(q);
  d.offer({true, 2});
  d.flush(q);
  d.offer({false, 0});
  d.flush(q);
  q.full = false;
  d.flush(q);
  d.flush(q);
  CHECK_EQ(q.sent, std::string("d1 u "));
}

TEST("touch delivery: a refused touch is not sent once reads fail, nor is a lift for it") {
  hg::TouchDelivery<Sample> d;
  Queue q;
  q.full = true;
  d.offer({true, 1});
  d.flush(q);
  q.full = false;
  d.read_failed();
  d.flush(q);
  d.offer({false, 0});  // the port gives up on the held touch
  d.flush(q);
  CHECK_EQ(q.sent, std::string(""));
  d.offer({true, 2});  // reads work again, finger still down
  d.flush(q);
  d.read_failed();
  d.offer({false, 0});  // a lift the app is owed still goes out
  d.flush(q);
  CHECK_EQ(q.sent, std::string("d2 u "));
}
