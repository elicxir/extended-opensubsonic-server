// An Output for tests: records what it is told, and lets the test end or break tracks.
#pragma once

#include <mutex>
#include <string>

#include "eos/client/output.h"

namespace eos::client::test {

class FakeOutput : public Output {
 public:
  bool ok() const override { return true; }
  std::string problem() const override { return {}; }
  void play(const std::string& url, double start, bool paused, const TrackInfo&) override {
    std::lock_guard lock(mutex_);
    url_ = url;
    pos_ = start;
    paused_ = paused;
    next_.clear();
    ++plays_;
  }
  void set_next(const std::string& url, const TrackInfo&) override {
    std::lock_guard lock(mutex_);
    next_ = url;
  }
  void set_paused(bool p) override {
    std::lock_guard lock(mutex_);
    paused_ = p;
  }
  void seek(double s) override {
    std::lock_guard lock(mutex_);
    pos_ = s;
  }
  void stop() override {
    std::lock_guard lock(mutex_);
    url_.clear();
    next_.clear();
    ++stops_;
  }
  void set_volume(int v) override {
    std::lock_guard lock(mutex_);
    volume_ = v;
  }
  void set_muted(bool) override {}
  double position() const override {
    std::lock_guard lock(mutex_);
    return pos_;
  }
  double duration() const override { return 120; }

  std::string url() const {
    std::lock_guard lock(mutex_);
    return url_;
  }
  std::string next() const {
    std::lock_guard lock(mutex_);
    return next_;
  }
  bool paused() const {
    std::lock_guard lock(mutex_);
    return paused_;
  }
  int volume() const {
    std::lock_guard lock(mutex_);
    return volume_;
  }
  void fail() { emit_failed("broken"); }
  // The stream broke off at `at` seconds.
  void cut_at(double at) {
    {
      std::lock_guard lock(mutex_);
      pos_ = at;
    }
    emit_finished();
  }
  int plays() const {
    std::lock_guard lock(mutex_);
    return plays_;
  }
  double start() const { return position(); }
  // The current track played to its end, and the next one (if any) took over.
  void end_track() {
    std::string next;
    {
      std::lock_guard lock(mutex_);
      pos_ = 120;
      next = next_;
      if (!next.empty()) {
        url_ = next;
        next_.clear();
        pos_ = 0;
      }
    }
    if (!next.empty())
      emit_advanced();
    else
      emit_finished();
  }

 private:
  mutable std::mutex mutex_;
  std::string url_, next_;
  double pos_ = 0;
  bool paused_ = false;
  int volume_ = -1;
  int plays_ = 0, stops_ = 0;
};

}  // namespace eos::client::test
