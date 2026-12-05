#pragma once

#include "photospider/data/storage.hpp"

namespace ps::data_internal {
// Private, uninitialized Host workspace for an attested synchronous kernel.
// The executor has admitted its full capacity before allocation.
class PHOTOSPIDER_API PrivateHostScratch final {
 public:
  static Result<MutableBuffer> allocate_dense(const BufferAllocator& allocator,
                                              std::uint64_t bytes);
};
}  // namespace ps::data_internal
