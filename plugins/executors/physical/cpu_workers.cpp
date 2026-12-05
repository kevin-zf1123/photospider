#include "plugins/executors/physical/cpu_workers.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "plugins/executors/physical/fair_admission.hpp"

namespace ps::execution_internal {
std::uint64_t CpuWorkers::metadata_bytes(
    std::uint32_t count, std::uint32_t queue_capacity) noexcept {
  return sizeof(CpuWorkers) + std::uint64_t{count} * sizeof(std::thread) +
         std::uint64_t{queue_capacity} * sizeof(CpuWork);
}
CpuWorkers::CpuWorkers(std::uint32_t count, std::uint32_t queue_capacity,
                       ResourceLease metadata, FairAdmission& admission,
                       const std::atomic<std::uint32_t>& executing_runs)
    : allocation_(std::move(metadata)),
      admission_(admission),
      executing_runs_(executing_runs),
      limit_(count) {
  if (!count || count > 4096 || !queue_capacity)
    throw std::invalid_argument("invalid CPU worker or queue capacity");
  queue_.resize(queue_capacity);
  allocation_.commit(queue_.capacity() * sizeof(CpuWork));
  workers_.reserve(count);
  allocation_.commit(workers_.capacity() * sizeof(std::thread));
  try {
    for (std::uint32_t i = 0; i < count; ++i)
      workers_.emplace_back([this] { worker(); });
  } catch (...) {
    close();
    throw;
  }
}
CpuWorkers::~CpuWorkers() noexcept {
  close();
}

CpuSubmission CpuWorkers::submit(CpuWork work) {
  if (!work.invoke || !work.complete || work.weight != 1)
    return CpuSubmission::Invalid;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closing_)
      return CpuSubmission::Closed;
    if (queued_tasks_ == queue_.size())
      return CpuSubmission::Busy;
    queue_[(head_ + count_) % queue_.size()] = work;
    ++count_;
    queued_tasks_ += work.weight;
  }
  ready_.notify_one();
  return CpuSubmission::Accepted;
}

CpuSubmission CpuWorkers::submit_ready(void* context, AcquireWork acquire,
                                       CpuWork* inline_work) {
  if (inline_work)
    *inline_work = {};
  if (!acquire)
    return CpuSubmission::Invalid;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closing_)
      return CpuSubmission::Closed;
    if (queued_tasks_ == queue_.size())
      return CpuSubmission::Busy;
    const bool borrow = inline_work && !count_ && active_ < limit_;
    const auto available = borrow ? 1 : queue_.size() - queued_tasks_;
    auto work = acquire(context, available);
    if (!work.invoke || !work.complete || !work.weight ||
        work.weight > available)
      return CpuSubmission::Invalid;
    if (borrow) {
      *inline_work = work;
      peak_ = std::max(peak_, ++active_);
      return CpuSubmission::Accepted;
    }
    queue_[(head_ + count_) % queue_.size()] = work;
    ++count_;
    queued_tasks_ += work.weight;
  }
  ready_.notify_one();
  return CpuSubmission::Accepted;
}

void CpuWorkers::execute_inline(CpuWork work) noexcept {
  work.invoke(work.context);
  work.complete(work.context);
  std::lock_guard<std::mutex> lock(mutex_);
  --active_;
  if (count_)
    ready_.notify_one();
  else if (!active_)
    idle_.notify_all();
}

void CpuWorkers::yield_packet(CpuWork& current) noexcept {
  bool freed_credit;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!count_)
      return;
    const auto next = queue_[head_];
    const auto other_tasks = queued_tasks_ - next.weight;
    if (current.weight > queue_.size() - other_tasks)
      return;
    // Replace the oldest queued job with the suffix at the tail. The mutex
    // publishes the cursor and lane scratch to the next worker. The current
    // worker continues with next and must stop using the old packet here.
    queue_[head_] = {};
    head_ = (head_ + 1) % queue_.size();
    queue_[(head_ + count_ - 1) % queue_.size()] = current;
    const auto was_full = queued_tasks_ == queue_.size();
    queued_tasks_ = other_tasks + current.weight;
    freed_credit = was_full && queued_tasks_ < queue_.size();
    current = next;
  }
  if (freed_credit)
    admission_.notify_available();
}

void CpuWorkers::worker() noexcept {
  for (;;) {
    CpuWork work;
    bool freed_credit;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      ready_.wait(lock, [this] {
        return (count_ && active_ < limit_) || (closing_ && !count_);
      });
      if (!count_)
        return;
      work = queue_[head_];
      queue_[head_] = {};
      head_ = (head_ + 1) % queue_.size();
      --count_;
      if (closing_ && !count_)
        ready_.notify_all();
      freed_credit = queued_tasks_ == queue_.size();
      queued_tasks_ -= work.weight;
      peak_ = std::max(peak_, ++active_);
    }
    if (freed_credit)
      admission_.notify_available();
    while (work.weight > 1) {
      work.invoke(work.context);
      --work.weight;
      if (executing_runs_.load(std::memory_order_relaxed) > 1)
        yield_packet(work);
    }
    work.invoke(work.context);
    work.complete(work.context);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      --active_;
      if (!active_ && !count_)
        idle_.notify_all();
    }
  }
}

void CpuWorkers::drain() {
  std::unique_lock<std::mutex> lock(mutex_);
  idle_.wait(lock, [this] { return !count_ && !active_; });
}
std::size_t CpuWorkers::peak_active() {
  std::lock_guard<std::mutex> lock(mutex_);
  return peak_;
}
void CpuWorkers::close() noexcept {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    closing_ = true;
  }
  ready_.notify_all();
  for (auto& worker : workers_)
    if (worker.joinable())
      worker.join();
  drain();
}
}  // namespace ps::execution_internal
