#include "touch_trace.hpp"

#include "check.hpp"

TEST("touch trace: motion stays one contact, a lift and new press show separately") {
  hg::TouchTrace trace;
  trace.sample(1, true, 2, 3, false);
  CHECK_EQ(trace.report(2), "@touch off");
  trace.start(100);
  trace.sample(102, false, 0, 0, false);
  trace.sample(110, true, 206, 65, true);
  trace.sample(120, true, 200, 80, false);
  trace.sample(150, false, 0, 0, false);
  trace.sample(155, true, 201, 75, false);
  CHECK_EQ(trace.report(160), "@touch on count=2\ndown=10 x=206 y=65 title=1 drift=15 samples=2 up=50\n"
                              "down=55 x=201 y=75 title=0 drift=0 samples=1 up=-");
  trace.stop();
  CHECK_EQ(trace.report(170), "@touch off");
}

TEST("touch trace: restarts cleanly, bounds history and expires across clock wrap") {
  hg::TouchTrace trace;
  trace.start(UINT32_MAX - 10);
  for (int i = 0; i < 13; ++i) {
    trace.sample(i * 2, true, 100 + i, 22, false);
    trace.sample(i * 2 + 1, false, 0, 0, false);
  }
  const auto report = trace.report(30);
  CHECK(report.find("@touch on count=13\ndown=13 x=101 ") == 0);
  CHECK(report.find("x=112 ") != std::string::npos);
  CHECK_EQ(trace.report(300000), "@touch off");
  trace.start(300001);
  CHECK_EQ(trace.report(300002), "@touch on count=0");
}
