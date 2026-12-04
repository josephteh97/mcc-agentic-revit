#include "mcp/dispatcher.hpp"

namespace mcc::mcp {

void Dispatcher::set_owner_thread(std::thread::id id) { owner_ = id; }

bool Dispatcher::on_owner_thread() const { return owner_ && *owner_ == std::this_thread::get_id(); }

std::size_t Dispatcher::run_pending() {
  std::deque<std::function<void()>> jobs;
  {
    std::lock_guard lk(mu_);
    jobs.swap(queue_);
  }
  for (auto& j : jobs) j();
  return jobs.size();
}

void Dispatcher::stop() {
  std::deque<std::function<void()>> jobs;
  {
    std::lock_guard lk(mu_);
    stopped_ = true;
    jobs.swap(queue_);
  }
  // Dropping a packaged_task without running it makes its future throw broken_promise,
  // which unblocks the waiting caller.
  jobs.clear();
}

void Dispatcher::wait_for_work(std::chrono::milliseconds timeout) {
  std::unique_lock lk(mu_);
  cv_.wait_for(lk, timeout, [&] { return !queue_.empty() || stopped_; });
}

}  // namespace mcc::mcp
