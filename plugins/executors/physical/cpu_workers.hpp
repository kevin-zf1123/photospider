#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include "photospider/core/resource_observation.hpp"

namespace ps::execution_internal {
class FairAdmission;
/** @brief A borrowed packet with an ordered cursor owned by its context.
 * invoke processes the next member and advances the cursor. weight counts the
 * members still to invoke. complete publishes the packet once all members
 * have returned. Both callbacks are noexcept and do not start nested work.
 */
struct CpuWork final {
  void* context = nullptr;
  void (*invoke)(void* context) noexcept = nullptr;
  void (*complete)(void* context) noexcept = nullptr;
  std::size_t weight = 1;
};
using AcquireWork = CpuWork(void*, std::size_t) noexcept;

enum class CpuSubmission : std::uint8_t { Accepted, Busy, Closed, Invalid };

/** @brief Context-owned bounded CPU workers for fixed physical invocations.
 * The FIFO and worker storage allocate at construction. submit allocates
 * nothing. Accepted packets invoke each member once and complete once, even
 * during shutdown. Rejection transfers no borrowing.
 * Independent Run coordinators may submit concurrently. drain/destruction
 * must run outside this pool's callbacks and after submitters have stopped.
 */
class CpuWorkers final {
 public:
  static std::uint64_t metadata_bytes(std::uint32_t count,
                                      std::uint32_t queue_capacity) noexcept;
  CpuWorkers(std::uint32_t count, std::uint32_t queue_capacity,
             ResourceLease metadata, FairAdmission& admission,
             const std::atomic<std::uint32_t>& executing_runs);
  ~CpuWorkers() noexcept;
  CpuWorkers(const CpuWorkers&) = delete;
  CpuWorkers& operator=(const CpuWorkers&) = delete;
  CpuSubmission submit(CpuWork work);
  /** @brief Claim one ready invocation only when queue capacity is available.
   * acquire runs under the queue lock and must not allocate, block or throw.
   * A nonempty packet must weigh at least one and at most the available count.
   * An empty descriptor means no ready work. Busy/Closed never call acquire.
   * If inline_work is supplied and an active credit is idle with an empty
   * queue, claim one task for the caller. A populated inline_work must be
   * passed exactly once to execute_inline after releasing the admission lock.
   */
  CpuSubmission submit_ready(void* context, AcquireWork acquire,
                             CpuWork* inline_work = nullptr);
  // An accepted inline item owns an active worker credit. Run both callbacks
  // outside the queue/admission locks before making the credit available.
  void execute_inline(CpuWork work) noexcept;
  void drain();
  /** @brief Stop new submissions and join every worker after accepted drain.
   * Call once after all Run coordinators have stopped submitting.
   */
  void shutdown() noexcept { close(); }
  std::size_t peak_active();
  std::uint32_t queue_capacity() const noexcept {
    return static_cast<std::uint32_t>(queue_.size());
  }

 private:
  void worker() noexcept;
  void yield_packet(CpuWork& current) noexcept;
  void close() noexcept;
  core_internal::MetadataAllocation allocation_;
  FairAdmission& admission_;
  const std::atomic<std::uint32_t>& executing_runs_;
  const std::size_t limit_;
  std::mutex mutex_;
  std::condition_variable ready_, idle_;
  std::vector<CpuWork> queue_;
  std::vector<std::thread> workers_;
  std::size_t head_ = 0, count_ = 0, active_ = 0, peak_ = 0;
  std::size_t queued_tasks_ = 0;
  bool closing_ = false;
};
}  // namespace ps::execution_internal
