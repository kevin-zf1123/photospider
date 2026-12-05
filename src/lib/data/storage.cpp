#include "photospider/data/storage.hpp"

#include <algorithm>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <utility>
#if defined(__linux__) || defined(__APPLE__)
#include <sys/mman.h>
#endif
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "data/private_host_output.hpp"
#include "data/private_host_scratch.hpp"
#include "photospider/core/checked_math.hpp"
#include "photospider/core/resource_allocator.hpp"

namespace ps {
namespace data_internal {
// Immutable provenance links are shared by allocator copies and buffers. The
// quota counter is separately synchronized; parent links never change.
struct AllocationScope final {
  std::shared_ptr<const AllocationScope> parent;
  std::mutex mutex;
  std::uint64_t live = 0;
};
}  // namespace data_internal
namespace {
struct CpuMapping {
  std::uint8_t* data = nullptr;
  std::size_t bytes = 0;
};
CpuMapping map_zeroed_cpu_pages(std::uint64_t size, std::uint64_t alignment,
                                bool dense_host) {
#if defined(__linux__) || defined(__APPLE__)
#if defined(__APPLE__)
  static_cast<void>(dense_host);
  constexpr std::uint64_t minimum_mapping = UINT64_C(32) * 1024 * 1024;
#else
  const std::uint64_t minimum_mapping =
      (dense_host ? UINT64_C(4) : UINT64_C(1)) * 1024 * 1024;
#endif
  if (size >= minimum_mapping) {
    static const auto page_size = sysconf(_SC_PAGESIZE);
    if (page_size > 0 && page_size % 2 == 0 &&
        static_cast<std::uint64_t>(page_size) % alignment == 0) {
      const auto page = static_cast<std::size_t>(page_size);
      if (size <= SIZE_MAX - (page - 1)) {
        const auto bytes =
            (static_cast<std::size_t>(size) + page - 1) / page * page;
        auto* mapped = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mapped == MAP_FAILED)
          throw std::bad_alloc();
        if (!mapped) {
          static_cast<void>(munmap(mapped, bytes));
          throw std::bad_alloc();
        }
        // Anonymous mappings preserve the public zero-initialization contract
        // without touching unused scratch or serializing its first writes.
        return {static_cast<std::uint8_t*>(mapped), bytes};
      }
    }
  }
#else
  static_cast<void>(size);
  static_cast<void>(alignment);
  static_cast<void>(dense_host);
#endif
  return {};
}
// Advise complete aligned interior ranges before the first touch. This is a
// hint: allocation, zero initialization and ownership do not depend on THP.
void advise_large_cpu_pages(std::uint8_t* base, std::uint64_t size) noexcept {
#if defined(__linux__) && defined(MADV_HUGEPAGE)
  constexpr std::uint64_t granularity = UINT64_C(2) * 1024 * 1024;
  if (size >= UINT64_C(32) * 1024 * 1024) {
    const auto address = reinterpret_cast<std::uintptr_t>(base);
    const auto offset = (granularity - address % granularity) % granularity;
    if (offset < size) {
      const auto length = (size - offset) / granularity * granularity;
      if (length)
        static_cast<void>(madvise(
            base + offset, static_cast<std::size_t>(length), MADV_HUGEPAGE));
    }
  }
#else
  static_cast<void>(base);
  static_cast<void>(size);
#endif
}
void notify_failure(const BufferAllocator::FailureObserver& observer,
                    const Status& status) noexcept {
  if (observer) {
    try {
      observer(status);
    } catch (...) {
    }
  }
}
}  // namespace
std::size_t host_page_alignment() noexcept {
  static const std::size_t size = []() -> std::size_t {
#if defined(_WIN32)
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return info.dwPageSize;
#else
    return static_cast<std::size_t>(getpagesize());
#endif
  }();
  return size;
}

ByteView CpuStorage::bytes() const noexcept {
  if (native_owner_)
    return ByteView(native_bytes_, static_cast<std::size_t>(byte_size_));
  if (adopted_)
    return ByteView(adopted_->data(), adopted_->size());
  return ByteView(allocated_.get(), static_cast<std::size_t>(capacity_));
}
void CpuStorage::AlignedDelete::operator()(
    std::uint8_t* pointer) const noexcept {
#if defined(__linux__) || defined(__APPLE__)
  if (alignment_or_mapping & 1) {
    static_cast<void>(munmap(pointer, alignment_or_mapping & ~std::size_t{1}));
    return;
  }
#endif
  ::operator delete(pointer, std::align_val_t(alignment_or_mapping));
}
CpuStorage::~CpuStorage() noexcept = default;
std::uint8_t* MutableBuffer::data() noexcept {
  return storage_ ? (storage_->native_owner_ ? storage_->native_bytes_
                                             : storage_->allocated_.get())
                  : nullptr;
}
std::size_t MutableBuffer::size() const noexcept {
  return storage_ ? static_cast<std::size_t>(storage_->native_owner_
                                                 ? storage_->byte_size_
                                                 : storage_->capacity_)
                  : 0;
}
std::shared_ptr<const CpuStorage> MutableBuffer::freeze() && noexcept {
  if (storage_)
    storage_->native_writable_ = false;
  return std::move(storage_);
}
BufferAllocator::BufferAllocator(Reserve reserve,
                                 std::shared_ptr<const void> domain)
    : reserve_(std::move(reserve)), domain_(std::move(domain)) {}
bool BufferAllocator::owns(const CpuStorage& storage) const noexcept {
  return domain_ && domain_ == storage.domain_;
}
bool BufferAllocator::same_owner(const BufferAllocator& other) const noexcept {
  return domain_ && domain_ == other.domain_;
}
BufferAllocator BufferAllocator::limited(std::uint64_t maximum_bytes,
                                         FailureObserver failure) const {
  return limited_impl(maximum_bytes, std::move(failure), false);
}
BufferAllocator BufferAllocator::limited_requested(
    std::uint64_t maximum_bytes, FailureObserver failure) const {
  return limited_impl(maximum_bytes, std::move(failure), true);
}
BufferAllocator BufferAllocator::limited_impl(std::uint64_t maximum_bytes,
                                              FailureObserver failure,
                                              bool requested) const {
  try {
    using State = data_internal::AllocationScope;
    struct Lease {
      std::shared_ptr<State> state;
      std::uint64_t bytes = 0;
      std::shared_ptr<void> parent;
      ~Lease() {
        if (bytes) {
          std::lock_guard<std::mutex> lock(state->mutex);
          state->live -= bytes;
        }
      }
    };
    auto state = metadata_budget_
                     ? std::allocate_shared<State>(
                           ResourceAllocator<State>(*metadata_budget_))
                     : std::make_shared<State>();
    state->parent = allocation_scope_;
    const auto limited_reserve = [state, maximum_bytes,
                                  budget = metadata_budget_](Reserve parent) {
      return Reserve([parent = std::move(parent), state, budget,
                      maximum_bytes](std::uint64_t bytes) {
        auto lease =
            budget
                ? std::allocate_shared<Lease>(ResourceAllocator<Lease>(*budget))
                : std::make_shared<Lease>();
        lease->state = state;
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          if (!core_internal::can_add(bytes, state->live, maximum_bytes))
            return Result<std::shared_ptr<void>>(
                Status{ErrorCode::ResourceExhausted,
                       "allocator live sublimit exceeded",
                       FailureReason::CapacityLimit});
          state->live += bytes;
          lease->bytes = bytes;
        }
        if (parent) {
          auto reserved = parent(bytes);
          if (!reserved.ok())
            return Result<std::shared_ptr<void>>(reserved.status());
          lease->parent = reserved.take_value();
        }
        return Result<std::shared_ptr<void>>(std::move(lease));
      });
    };
    auto result = *this;
    if (requested) {
      result.requested_reserve_ = limited_reserve(requested_reserve_);
    } else {
      result.reserve_ = limited_reserve(reserve_);
      result.native_shared_reserve_ = limited_reserve(
          native_shared_reserve_ ? native_shared_reserve_ : reserve_);
      if (allocation_committed_) {
        result.allocation_committed_ = [parent = allocation_committed_](
                                           const std::shared_ptr<void>& owner,
                                           std::uint64_t bytes,
                                           std::uint64_t metadata) {
          const auto lease = std::static_pointer_cast<Lease>(owner);
          parent(lease->parent, bytes, metadata);
        };
      }
    }
    result.allocation_scope_ = state;
    result.failure_ = [parent = failure_,
                       observer = failure](const Status& status) {
      if (parent) {
        try {
          parent(status);
        } catch (...) {
        }
      }
      if (observer) {
        try {
          observer(status);
        } catch (...) {
        }
      }
    };
    return result;
  } catch (const std::bad_alloc&) {
    notify_failure(
        failure_,
        {ErrorCode::ResourceExhausted, {}, FailureReason::CapacityLimit});
    notify_failure(
        failure,
        {ErrorCode::ResourceExhausted, {}, FailureReason::CapacityLimit});
    throw;
  } catch (...) {
    notify_failure(
        failure_,
        {ErrorCode::OperationFailed, {}, FailureReason::HostException});
    notify_failure(
        failure,
        {ErrorCode::OperationFailed, {}, FailureReason::HostException});
    throw;
  }
}

bool BufferAllocator::owns_allocation(
    const MutableBuffer& buffer) const noexcept {
  return buffer.storage_ && owns_allocation(*buffer.storage_);
}
bool BufferAllocator::owns_allocation(
    const CpuStorage& storage) const noexcept {
  if (!allocation_scope_)
    return false;
  for (auto scope = storage.allocation_scope_; scope; scope = scope->parent)
    if (scope == allocation_scope_)
      return true;
  return false;
}
Result<MutableBuffer> BufferAllocator::allocate(std::uint64_t size) const {
  return allocate_impl(size, host_page_alignment());
}
Result<MutableBuffer> BufferAllocator::allocate_aligned(
    std::uint64_t size, std::uint64_t alignment) const {
  if (!alignment || (alignment & (alignment - 1)))
    return Result<MutableBuffer>(
        {ErrorCode::InvalidArgument, "invalid host allocation alignment"});
  return allocate_aligned_impl(
      size, std::max<std::uint64_t>(alignment, host_page_alignment()), false);
}
Result<MutableBuffer> BufferAllocator::allocate_aligned_impl(
    std::uint64_t size, std::uint64_t alignment, bool dense_host) const {
  if (!alignment || (alignment & (alignment - 1)) || alignment > SIZE_MAX)
    return Result<MutableBuffer>(
        {ErrorCode::InvalidArgument, "invalid host allocation alignment"});
  if (native_allocate_)
    return Result<MutableBuffer>({ErrorCode::BackendUnavailable,
                                  "native alignment requires preparation"});
  return allocate_impl(
      size, std::max<std::uint64_t>(alignment, alignof(std::max_align_t)),
      dense_host);
}
Result<MutableBuffer> data_internal::PrivateHostOutput::allocate(
    const BufferAllocator& allocator, std::uint64_t size,
    std::uint64_t alignment, bool dense) {
  if (allocator.native_allocate_ || !alignment ||
      (alignment & (alignment - 1)) || alignment > SIZE_MAX)
    return Result<MutableBuffer>(
        {ErrorCode::InvalidArgument, "invalid private Host output allocation"});
  return allocator.allocate_impl(
      size, std::max<std::uint64_t>(alignment, host_page_alignment()), dense,
      BufferAllocator::HostAllocationMode::OverwrittenOutput);
}
Result<MutableBuffer> data_internal::PrivateHostScratch::allocate_dense(
    const BufferAllocator& allocator, std::uint64_t bytes) {
  if (allocator.native_allocate_)
    return Result<MutableBuffer>({ErrorCode::InvalidArgument,
                                  "private scratch requires a Host allocator"});
  return allocator.allocate_impl(
      bytes, alignof(std::max_align_t), false,
      BufferAllocator::HostAllocationMode::PrivateScratchHeap);
}
Result<MutableBuffer> BufferAllocator::allocate_impl(
    std::uint64_t size, std::uint64_t alignment, bool dense_host,
    HostAllocationMode mode) const {
  const auto reject = [&](Status status) {
    if (failure_) {
      try {
        failure_(status);
      } catch (...) {
      }
    }
    return Result<MutableBuffer>(std::move(status));
  };
  try {
    if (size == 0 || size > static_cast<std::uint64_t>(INT64_MAX) ||
        size > std::numeric_limits<std::size_t>::max()) {
      return reject(Status{ErrorCode::ResourceExhausted,
                           "CPU allocation size is not addressable",
                           FailureReason::CapacityLimit});
    }
    std::shared_ptr<void> requested_lease;
    if (requested_reserve_) {
      auto reserved = requested_reserve_(size);
      if (!reserved.ok())
        return reject(reserved.status());
      requested_lease = reserved.take_value();
    }
    if (native_allocate_) {
      auto result =
          native_allocate_(size, reserve_, domain_, allocation_committed_);
      if (!result.ok())
        return reject(result.status());
      if (!result.value().storage_ ||
          !result.value().storage_->bytes().data() ||
          result.value().size() != size ||
          result.value().storage_->capacity() < size ||
          result.value().storage_->domain_ != domain_)
        return reject({ErrorCode::InvalidArgument,
                       "native factory returned invalid backing"});
      result.value().storage_->allocation_scope_ = allocation_scope_;
      result.value().storage_->requested_lease_ = std::move(requested_lease);
      return result;
    }
    std::shared_ptr<void> storage_lease;
    if (reserve_) {
      auto lease = reserve_(size);
      if (!lease.ok())
        return reject(lease.status());
      storage_lease = lease.take_value();
    }
    MutableBuffer result;
    auto owner = std::unique_ptr<CpuStorage>(new CpuStorage());
    owner->lease_ = std::move(storage_lease);
    if (allocation_committed_)
      allocation_committed_(owner->lease_, 0, sizeof(CpuStorage));
    result.storage_ = std::shared_ptr<CpuStorage>(std::move(owner));
    result.storage_->domain_ = domain_;
    result.storage_->allocation_scope_ = allocation_scope_;
    result.storage_->requested_lease_ = std::move(requested_lease);
    const auto mapping =
        mode == HostAllocationMode::PrivateScratchHeap
            ? CpuMapping{}
            : map_zeroed_cpu_pages(size, alignment, dense_host);
    if (mapping.data) {
      result.storage_->allocated_ = {
          mapping.data, CpuStorage::AlignedDelete{mapping.bytes | 1}};
    } else {
      result.storage_->allocated_ = {
          static_cast<std::uint8_t*>(::operator new(
              static_cast<std::size_t>(size),
              std::align_val_t(static_cast<std::size_t>(alignment)))),
          CpuStorage::AlignedDelete{static_cast<std::size_t>(alignment)}};
    }
    advise_large_cpu_pages(result.storage_->allocated_.get(), size);
    if (!mapping.data && mode == HostAllocationMode::Zeroed)
      std::fill_n(result.storage_->allocated_.get(),
                  static_cast<std::size_t>(size), std::uint8_t{0});
    result.storage_->capacity_ = size;
    if (allocation_committed_)
      allocation_committed_(result.storage_->lease_, size, 0);
    return Result<MutableBuffer>(std::move(result));
  } catch (const std::bad_alloc&) {
    return reject(
        Status{ErrorCode::ResourceExhausted, {}, FailureReason::CapacityLimit});
  } catch (...) {
    return reject(
        Status{ErrorCode::OperationFailed, {}, FailureReason::HostException});
  }
}

Result<MutableBuffer> MutableBuffer::adopt_shared(
    std::uint8_t* bytes, std::uint64_t size, std::uint64_t capacity,
    std::shared_ptr<void> native, std::shared_ptr<const void> native_domain,
    std::shared_ptr<const void> domain, std::shared_ptr<void> lease) {
  if (!bytes || !size || capacity < size || !native || !native_domain)
    return Result<MutableBuffer>(
        {ErrorCode::InvalidArgument, "invalid shared backing"});
  MutableBuffer buffer;
  buffer.storage_.reset(new CpuStorage);
  auto& s = *buffer.storage_;
  s.domain_ = std::move(domain);
  s.native_domain_ = std::move(native_domain);
  s.native_owner_ = std::move(native);
  s.lease_ = std::move(lease);
  s.native_bytes_ = bytes;
  s.capacity_ = capacity;
  s.byte_size_ = size;
  s.native_writable_ = true;
  return Result<MutableBuffer>(std::move(buffer));
}
BufferAllocator BufferAllocator::native_adapter(NativeAllocate factory) const {
  auto copy = *this;
  if (native_shared_reserve_)
    copy.reserve_ = native_shared_reserve_;
  copy.native_allocate_ = std::move(factory);
  return copy;
}
void BufferAllocator::set_reservations(Reserve host, Reserve shared,
                                       AllocationCommit commit) {
  reserve_ = std::move(host);
  native_shared_reserve_ = std::move(shared);
  allocation_committed_ = std::move(commit);
}
}  // namespace ps
