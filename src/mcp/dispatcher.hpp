#pragma once
// Runs work on one "owner" thread (the model/UI thread). Other threads (pipe clients, the agent
// worker) call call_sync(), which queues the job and blocks until the owner runs it in run_pending().
// Without an owner thread set, or when called from the owner thread, work runs inline.
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>

namespace mcc::mcp {

class DispatcherStopped : public std::runtime_error {
 public:
  DispatcherStopped() : std::runtime_error("MCC BIM Studio is shutting down") {}
};

class Dispatcher {
 public:
  void set_owner_thread(std::thread::id id = std::this_thread::get_id());
  bool on_owner_thread() const;

  // Executes all queued jobs. Call regularly from the owner thread (once per UI frame).
  std::size_t run_pending();

  // Rejects queued and future jobs with DispatcherStopped.
  void stop();

  template <class F>
  auto call_sync(F&& fn) -> decltype(fn()) {
    using R = decltype(fn());
    if (!owner_ || on_owner_thread()) return fn();
    auto task = std::make_shared<std::packaged_task<R()>>(std::forward<F>(fn));
    std::future<R> fut = task->get_future();
    {
      std::lock_guard lk(mu_);
      if (stopped_) throw DispatcherStopped();
      // The queue must hold the only reference: stop() drops queued jobs, which destroys the
      // packaged_task and turns fut.get() into a broken_promise instead of waiting forever.
      queue_.push_back([task = std::move(task)] { (*task)(); });
    }
    cv_.notify_all();
    return fut.get();
  }

  // Blocks the owner thread until a job arrives or timeout (for headless loops/tests).
  void wait_for_work(std::chrono::milliseconds timeout);

 private:
  std::optional<std::thread::id> owner_;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::function<void()>> queue_;
  bool stopped_ = false;
};

}  // namespace mcc::mcp
