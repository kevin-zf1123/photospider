#pragma once

#include <array>
#include <memory>
#include <mutex>

#include "photospider/execution/execution.hpp"

namespace ps::executor_sdk {
// Within one submit, the SDK may certify zero-base, exactly indexed Host
// tiles. The provider retrieves each backing from the supplied sealed Result.
struct CheckedHostBindings {
  static constexpr std::size_t maximum_inputs = 8;
  struct Value {
    std::size_t binding_index = 0;
    bool whole = false;
  };
  std::array<Value, maximum_inputs> values{};
  const physical::Program* program = nullptr;
  const ExecutionBindings* bindings = nullptr;
  Status charge_lookups(const ExecutionBindings&) const;
};
// Embedded in the provider's charged Context allocation. The last validation
// occupies fixed storage even during concurrent or changing submissions. Its
// key is the immutable Plan storage, shared by all preparations of that Plan.
struct HostInputCache {
  bool lookup(const std::shared_ptr<const void>& plan_owner,
              const ExecutionPlan& plan, const ExecutionBindings& bindings,
              CheckedHostBindings* out);
  void remember(const std::shared_ptr<const void>& plan_owner,
                const ExecutionPlan& plan, const ExecutionBindings& bindings,
                const CheckedHostBindings& checked);

 private:
  std::mutex mutex_;
  std::weak_ptr<const void> plan_owner_;
  std::array<WeakResultRef, CheckedHostBindings::maximum_inputs> sources_{};
  std::array<CheckedHostBindings::Value, CheckedHostBindings::maximum_inputs>
      values_{};
};
}  // namespace ps::executor_sdk
