#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "photospider/core/resources.hpp"
#include "photospider/core/work_balance.hpp"

namespace ps::core_internal {
// Reclaimable headroom for work-only checkpoints in one Run. Each successful
// debit is irrevocable. Unused balances are available to competing consumers.
class PHOTOSPIDER_API WorkCredits final {
 public:
  static Result<std::unique_ptr<WorkCredits>> create(const ResourceBudget& root,
                                                     std::size_t lanes,
                                                     bool optional = false);
  ~WorkCredits();
  WorkCredits(const WorkCredits&) = delete;
  WorkCredits& operator=(const WorkCredits&) = delete;
  // A nonzero request, on a valid lane. Multiple helpers may share a lane.
  bool take(std::size_t lane, std::uint64_t amount) noexcept {
    return lanes_[lane].take(amount);
  }
  WorkBalance& balance(std::size_t lane) noexcept { return lanes_[lane]; }
  // The Run serializes refills and folds. A miss is silent and charges zero.
  bool refill(std::size_t lane, std::uint64_t amount,
              std::uint64_t run_remaining) noexcept;
  // Revoke this group's headroom and return usage since the last fold.
  std::uint64_t fold() noexcept;

 private:
  friend struct ps::ResourceBudget::Impl;
  WorkCredits(const ResourceBudget& root, ResourceLease lease,
              std::size_t count);
  void recall_locked() noexcept;
  ResourceBudget root_;
  ResourceLease metadata_;
  const std::size_t count_;
  std::unique_ptr<WorkBalance[]> lanes_;
  // Everything below is protected by the root mutex. outstanding_ includes
  // actual, unfolded usage plus precisely the sum of unspent lane balances.
  std::uint64_t outstanding_ = 0;
  WorkCredits* next_ = nullptr;
};
}  // namespace ps::core_internal
