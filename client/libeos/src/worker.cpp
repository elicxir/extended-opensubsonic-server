#include "worker.h"

namespace eos::client {

void Worker::start() {
  std::lock_guard lock(mutex_);
  if (running_) return;
  running_ = true;
  thread_ = std::thread([this] { run(); });
  id_ = thread_.get_id();
}

void Worker::stop() {
  {
    std::lock_guard lock(mutex_);
    if (!running_) return;
    running_ = false;
    tasks_.clear();
    timers_.clear();
  }
  wake_.notify_all();
  if (thread_.joinable()) {
    if (on_thread())
      thread_.detach();  // stopped from one of its own tasks
    else
      thread_.join();
  }
}

void Worker::post(std::function<void()> task) {
  {
    std::lock_guard lock(mutex_);
    if (!running_) return;
    tasks_.push_back(std::move(task));
  }
  wake_.notify_one();
}

uint64_t Worker::post_after(int64_t ms, std::function<void()> task) {
  uint64_t id;
  {
    std::lock_guard lock(mutex_);
    if (!running_) return 0;
    id = next_id_++;
    timers_.emplace(Clock::now() + std::chrono::milliseconds(ms), std::make_pair(id, std::move(task)));
  }
  wake_.notify_one();
  return id;
}

void Worker::cancel(uint64_t id) {
  std::lock_guard lock(mutex_);
  for (auto it = timers_.begin(); it != timers_.end(); ++it)
    if (it->second.first == id) {
      timers_.erase(it);
      return;
    }
}

void Worker::run() {
  std::unique_lock lock(mutex_);
  while (running_) {
    if (!tasks_.empty()) {
      auto task = std::move(tasks_.front());
      tasks_.pop_front();
      lock.unlock();
      task();
      lock.lock();
      continue;
    }
    if (!timers_.empty() && timers_.begin()->first <= Clock::now()) {
      auto task = std::move(timers_.begin()->second.second);
      timers_.erase(timers_.begin());
      lock.unlock();
      task();
      lock.lock();
      continue;
    }
    if (timers_.empty())
      wake_.wait(lock);
    else
      wake_.wait_until(lock, timers_.begin()->first);
  }
}

}  // namespace eos::client
