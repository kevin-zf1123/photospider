#pragma once

#include <atomic>
#include <cstdint>

namespace ps::core_internal {
class WorkCredits;
// Borrowed by a synchronous CPU invocation. Only the owning Root may refill
// or reclaim unused headroom. A successful positive debit is already issued.
class alignas(128) WorkBalance final {
 public:
  bool take(std::uint64_t amount) noexcept {
    auto prior = remaining_.load(std::memory_order_relaxed);
    while (amount && prior >= amount) {
      // A successful debit that observes a new grant
      // follows the root's preceding multi-lane checkpoint.
      if (remaining_.compare_exchange_weak(prior, prior - amount,
                                           std::memory_order_acquire,
                                           std::memory_order_relaxed))
        return true;
    }
    return false;
  }

 private:
  friend class WorkCredits;
  std::atomic<std::uint64_t> remaining_{0};
};
}  // namespace ps::core_internal
