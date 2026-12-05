#pragma once

#include <array>
#include <atomic>
#include <cstddef>

#include "photospider/core/cancellation.hpp"

namespace ps::core_internal {
// Internal allocation-free scalar polling view. The host must keep the source
// token alive and unchanged from borrow until the final poll.
// A combined token retains at most 64 source flags plus its own group flag.
// A Run may prebind flags for its synchronous CPU callbacks. Each callback
// must finish reading its borrowed context before return. Loads use acquire
// order, exactly as CancellationToken::cancelled().
struct CancellationPoll final {
  std::array<const std::atomic<bool>*, 65> flags{};
  std::size_t size = 0;
  static CancellationPoll borrow(const CancellationToken& token) noexcept;
};
}  // namespace ps::core_internal
