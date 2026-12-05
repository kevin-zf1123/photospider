#pragma once

#include <atomic>
#include <memory>
#include <vector>

#include "photospider/execution/execution.hpp"
#include "photospider/plugin/fixed_invocation.hpp"

namespace ps::benchmark {
// Explicit synchronous session for one pure ABI-8 Host task. All named
// results must be produced by the task. The callback receives immutable views
// that are valid only during this invocation. Copy samples to retain them.
// The session retains immutable input storage, prepared code, output and
// scratch. Concurrent and recursive invocations reject without modifying
// storage.
class BoundHostCall final : public std::enable_shared_from_this<BoundHostCall> {
 public:
  using Observer = void (*)(void*, const ps_kernel_const_view_v8*, std::size_t);
  static Result<std::shared_ptr<BoundHostCall>> prepare(
      const ExecutionPlan& plan, const ExecutionBindings& bindings,
      const ResourceBudget& budget);
  Status execute(Observer observer, void* context);
  const ExecutionPlan& plan() const { return plan_; }

 private:
  BoundHostCall() = default;
  ResourceLease metadata_;
  ExecutionPlan plan_;
  PreparedKernel kernel_;
  std::vector<ps_kernel_layout_v8> layouts_;
  std::vector<std::shared_ptr<const CpuStorage>> inputs_;
  std::vector<std::uint64_t> identities_;
  std::vector<ps_kernel_const_view_v8> reads_, results_;
  std::vector<ps_kernel_mutable_view_v8> writes_;
  std::vector<MutableBuffer> outputs_;
  MutableBuffer scratch_;
  ps_kernel_scratch_v8 scratch_view_{};
  ps_kernel_invocation_v8 invocation_{};
  std::atomic_flag busy_ = ATOMIC_FLAG_INIT;
};
}  // namespace ps::benchmark
