#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include "photospider/core/status.hpp"

namespace ps {
class ExecutionContext;
class CpuStorage;
class BufferAllocator;
namespace data_internal {
class ResourceStorageAccess;
}
namespace core_internal {
class WorkCredits;
struct ResourcePayloadAccess;
struct ResourceMetadataAccess;
class ResourcePayloadScope;
class ResourceMetadataScope;
}  // namespace core_internal

/** @brief Independent capacity constraints; overlapping dimensions are not
 * summed. Host includes Shared and Metadata; Device includes Shared. Referenced
 * is a separate bound on caller-owned input capacity.
 */
enum class ResourceKind : std::uint32_t {
  Host,
  Device,
  Shared,
  Metadata,
  Referenced,
  Entries,
  Queue,
  /** @brief Computation-buffer bytes; preserves maximum_live_bytes as a
     sublimit. */
  Payload,
  Count
};

/** @brief Fixed, allocation-free capacity vector, initialized to zero. */
struct PHOTOSPIDER_API ResourceCapacity final {
  std::array<std::uint64_t, static_cast<std::size_t>(ResourceKind::Count)>
      values{};
  std::uint64_t& operator[](ResourceKind kind) noexcept {
    return values[static_cast<std::size_t>(kind)];
  }
  std::uint64_t operator[](ResourceKind kind) const noexcept {
    return values[static_cast<std::size_t>(kind)];
  }
  /** @brief Host payload, with optional metadata already included in bytes. */
  static ResourceCapacity host(std::uint64_t bytes, std::uint64_t metadata = 0);
};

/** @brief Allocation-free details of one failed reservation.
 * requested includes lease metadata. available is sampled under the admission
 * lock at rejection; exhausted is the first insufficient dimension, or empty
 * for allocator failure/overflow. It does not predict a later reservation.
 */
struct ResourceAdmissionFailure final {
  ResourceCapacity requested, available;
  std::optional<ResourceKind> exhausted;
};

/** @brief Explicit managed-capacity limits, independent of optional cache.
 * The scope is requested payload and C++ object capacity, not allocator
 * headers, thread stacks, provider-private state, OS page cache, device drivers
 * or RSS. Uninstrumented allocations are outside this model and cannot inherit
 * its guarantee. Resource exhaustion is finite failure, not a completion
 * promise.
 */
struct PHOTOSPIDER_API ResourceLimits final {
  ResourceCapacity capacity;
  /** @brief Capacity unavailable to ordinary stages; reserved for cleanup. */
  ResourceCapacity cleanup;
  std::uint64_t maximum_work = UINT64_MAX;
  std::uint64_t maximum_stages = UINT64_MAX;
  ResourceLimits();
};

/** @brief Cumulative quantities precharged atomically before submission. */
struct ResourceWork final {
  std::uint64_t work = 0, stages = 0;
};

/** @brief Synchronized capacity observations; peak is measured under this
 * model. */
struct ResourceStatistics final {
  ResourceCapacity live, peak, protected_cleanup, quarantined;
  ResourceWork issued;
  /** @brief Current/peak bytes at instrumented metadata allocation fences.
   * Includes lease objects and managed allocator blocks (only their headers
   * in Payload mode). Reservation alone does not commit its declared storage.
   * Excludes allocator-private overhead and uninstrumented owner storage.
   */
  std::uint64_t allocated_metadata_bytes = 0, peak_allocated_metadata_bytes = 0;
};

/** @brief Metadata capacity and allocation bytes attributed to one owner.
 * Reserved includes unused admitted capacity and lease objects. Allocated
 * counts successful managed allocations, excluding allocator-private overhead.
 * Copies of existing owners retain their original attribution.
 */
struct ResourceMetadataStatistics final {
  std::uint64_t reserved_bytes = 0, peak_reserved_bytes = 0;
  std::uint64_t allocated_bytes = 0, peak_allocated_bytes = 0;
};

class ResourceBudget;
/** @brief Shared reservation owner; aliases charge once and may outlive
 * context. A lease owns declared capacity, not payload bytes. Keep it until all
 * associated storage has retired. Growth admits the entire increment
 * atomically. Shrinking is legal only after corresponding storage is released
 * or an unissued action is abandoned. No operation refunds already issued work
 * or stages.
 */
class PHOTOSPIDER_API ResourceLease final {
 public:
  ResourceLease() = default;
  bool valid() const noexcept { return impl_ != nullptr; }
  ResourceCapacity capacity() const;
  Status grow(ResourceCapacity additional);
  Status shrink(ResourceCapacity released);
  /** @brief Keeps capacity charged permanently after unverified cleanup.
   * No allocation occurs; aliases all observe quarantine. This root cannot
   * reuse the capacity. Destroying the root ends observations, not OS cleanup.
   */
  void quarantine() noexcept;
  /** @brief Ends quarantine only after the provider verified physical cleanup.
   * The lease remains charged until release. Trusted provider code must not
   * call this merely because cleanup was attempted or cancellation requested.
   */
  void settle_quarantine() noexcept;

 private:
  friend class ResourceBudget;
  friend struct core_internal::ResourcePayloadAccess;
  friend struct core_internal::ResourceMetadataAccess;
  struct Impl;
  std::shared_ptr<Impl> impl_;
};

/** @brief Thread-safe root for capacity and cumulative work admission.
 * Admission never waits for another reservation. Metadata owner construction is
 * exception-safe; failed admission changes no dimension. Public callers and
 * trusted callbacks must declare their owned resources completely.
 */
class PHOTOSPIDER_API ResourceBudget final {
 public:
  /** @throws std::invalid_argument For inconsistent cleanup/capacity limits.
   * @throws std::bad_alloc For root bookkeeping outside the managed arena.
   */
  explicit ResourceBudget(ResourceLimits limits = {},
                          std::shared_ptr<const void> code_owner = {});
  /** @brief Native provider lease retained by every backing charged to this
   * root. */
  std::shared_ptr<const void> code_owner() const noexcept;
  /** @brief Per-lease object capacity added automatically to Host/Metadata.
   * Allocator control blocks and heap headers remain outside this model.
   */
  static std::uint64_t lease_metadata_bytes() noexcept;
  Result<ResourceLease> reserve(
      ResourceCapacity capacity,
      ResourceAdmissionFailure* failure = nullptr) const;
  Status consume(ResourceWork work) const;
  /** @brief Atomically admits all work dimensions before computation.
   * @param failure Receives the owning failure only when returning false;
   * unchanged on success. May be reused serially by the caller.
   * @return True on admission; false without incrementing any issued count.
   * Thread-safe for callers with distinct failure objects. Uses the same
   * limits, sticky resource failure and locking as consume().
   */
  bool try_consume(ResourceWork work, Status& failure) const;
  ResourceStatistics statistics() const;
  /** @brief Snapshot of ordinary capacity remaining in every dimension.
   * Excludes live reservations and protected cleanup capacity. This read
   * performs no admission and sets no sticky failure; concurrent reservations
   * may change availability before the caller's next reserve().
   */
  ResourceCapacity available_capacity() const;
  /** @brief Compares capacity ownership only; never a semantic result key. */
  bool same_owner(const ResourceBudget& other) const noexcept {
    return impl_ == other.impl_;
  }
  /** @brief Allocator charging payload plus actual CpuStorage object capacity.
   * Owner/control-block allocator overhead is explicitly outside this model.
   * Returned buffers retain this root and their charges until the last owner.
   */
  BufferAllocator allocator() const;
  /** @brief Retains an external allocation under the Referenced sublimit.
   * Charges its full capacity once per root, including simultaneous callers.
   * Returns an alias with unchanged CpuStorage identity; downstream views
   * retain the reference lease. Storage allocated by this root is already
   * charged.
   */
  Result<std::shared_ptr<const CpuStorage>> reference(
      std::shared_ptr<const CpuStorage> storage) const;

 private:
  friend class ResourceLease;
  friend class ExecutionContext;
  friend class core_internal::ResourcePayloadScope;
  friend class core_internal::WorkCredits;
  friend class core_internal::ResourceMetadataScope;
  friend class data_internal::ResourceStorageAccess;
  Result<ResourceLease> reserve_impl(ResourceCapacity capacity,
                                     ResourceAdmissionFailure* failure,
                                     bool optional) const;
  void set_reclaimer(
      std::function<void(const ResourceCapacity&)> reclaim) const;
  struct Impl;
  std::shared_ptr<Impl> impl_;
};
}  // namespace ps
