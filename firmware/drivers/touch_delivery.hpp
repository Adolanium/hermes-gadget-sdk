// Hands touch samples to an event queue that may be full, without losing a lift.
#pragma once

namespace hg {

// A lift the queue refused is retried, and goes before any later touch: without that, a new
// touch would replace it and two taps would reach the app as one. Motion keeps only the newest
// sample, and a tap that began and ended while the queue was full is dropped whole.
template <class Sample>
class TouchDelivery {
 public:
  void offer(const Sample& s) {
    down_due_ = s.touching;
    if (s.touching) {
      down_ = s;
    } else if (app_down_ && !lift_due_) {
      lift_ = s;
      lift_due_ = true;
    }
  }

  // The controller can't be read: a touch still waiting for the queue may be over, and delivering
  // it late could press something drawn since. The next good read offers it again.
  void read_failed() { down_due_ = false; }

  // Call on every poll, also without a new sample. `post` returns false when the queue is full.
  template <class Post>
  void flush(Post&& post) {
    if (lift_due_) {
      if (!post(lift_)) return;
      lift_due_ = app_down_ = false;
    }
    if (down_due_ && post(down_)) {
      down_due_ = false;
      app_down_ = true;
    }
  }

 private:
  Sample lift_{}, down_{};
  bool lift_due_ = false, down_due_ = false;
  bool app_down_ = false;  // the last sample the queue took had a finger down
};

}  // namespace hg
