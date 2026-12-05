#pragma once

#include "photospider/data/storage.hpp"

namespace ps::data_internal {
// Exclusive Host allocation for a trusted executor. Before any kernel or
// user can read its bytes, the executor must zero the complete allocation or
// overwrite it with a validated full COPY. Failed private outputs are
// discarded.
class PHOTOSPIDER_API PrivateHostOutput final {
 public:
  static Result<MutableBuffer> allocate(const BufferAllocator& allocator,
                                        std::uint64_t bytes,
                                        std::uint64_t alignment, bool dense);
};
}  // namespace ps::data_internal
