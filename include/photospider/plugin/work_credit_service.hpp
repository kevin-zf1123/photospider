#pragma once

#include <atomic>
#include <cstdint>

#include "photospider/core/export.hpp"
#include "photospider/core/work_balance.hpp"
#include "photospider/plugin/fixed_invocation_v9_api.h"

namespace ps::plugin_internal {
// Same-build implementation detail. The ordinary ABI entry still handles
// every request from consumers that only know ps_kernel_work_v9.
struct WorkCreditService final {
  core_internal::WorkBalance* balance;
  const std::atomic<bool>* stop;
  const std::atomic<bool>* user;
  ps_kernel_cancellation_v8 cancellation;
  ps_kernel_work_v9 after_miss;
  bool cancelled() const noexcept {
    return (user && user->load(std::memory_order_acquire)) ||
           stop->load(std::memory_order_acquire);
  }
  static PHOTOSPIDER_API ps_kernel_status_v8
  dispatch_v1(void*, std::uint64_t, std::uint64_t) noexcept;
  static const WorkCreditService* match(
      ps_kernel_work_v9 service, ps_kernel_cancellation_v8 cancel) noexcept {
    if (service.consume != dispatch_v1 || !service.context)
      return nullptr;
    const auto* view = static_cast<const WorkCreditService*>(service.context);
    return view->cancellation.context == cancel.context &&
                   view->cancellation.is_cancelled == cancel.is_cancelled
               ? view
               : nullptr;
  }
};
}  // namespace ps::plugin_internal
