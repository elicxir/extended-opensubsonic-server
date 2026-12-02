// Worker: one thread that runs posted tasks in order, and tasks after a delay.
// Used where several threads (the connection, the output, the application) feed one
// state that is changed only on this thread.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>

namespace eos::client {

class Worker {
 public:
  Worker() = default;
  ~Worker() { stop(); }
  Worker(const Worker&) = delete;
  Worker& operator=(const Worker&) = delete;

  void start();
  // Waits for the task that is running; drops the ones not yet run.
  void stop();
  bool on_thread() const { return std::this_thread::get_id() == id_; }

  // Ignored when the worker is not running.
  void post(std::function<void()> task);
  // Runs `task` after `ms`; returns an id for cancel().
  uint64_t post_after(int64_t ms, std::function<void()> task);
  void cancel(uint64_t id);

 private:
  void run();

  using Clock = std::chrono::steady_clock;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<std::function<void()>> tasks_;
  std::multimap<Clock::time_point, std::pair<uint64_t, std::function<void()>>> timers_;
  uint64_t next_id_ = 1;
  bool running_ = false;
  std::thread thread_;
  std::thread::id id_;
};

}  // namespace eos::client
