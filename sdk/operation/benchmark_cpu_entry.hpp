#pragma once

#include "photospider/plugin/fixed_invocation.hpp"

namespace ps::benchmark_internal {
// Borrow the operation entry while its PreparedKernel remains alive. The
// manual timing client establishes the same floating environment and measures
// only the callback, excluding wrapper validation and floating-state restore.
struct CpuEntry final {
  ps_kernel_cpu_invoke_v8 legacy = nullptr;
  ps_kernel_cpu_invoke_v9 work = nullptr;
  static CpuEntry from(const PreparedKernel& kernel) noexcept;
};
}  // namespace ps::benchmark_internal
