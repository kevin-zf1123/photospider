#pragma once

#include <cstdint>

#include "photospider/compiler/physical_program.hpp"
#include "photospider/core/checked_math.hpp"
#include "photospider/data/tensor_span.hpp"

namespace ps::execution_internal {
// Validated COPY layouts have identical shape, rank and element type. A
// nonzero result proves one memcpy initializes the complete Host allocation,
// with no padding left visible through the retained tile owner.
inline std::uint64_t full_host_copy(const physical::Program& p,
                                    const physical::TaskDesc& task) {
  if (task.kind != physical::TaskKind::Copy ||
      p.placements[task.placement].backend != physical::Backend::Cpu)
    return 0;
  const auto& tile = p.tiles[task.writes.front()];
  const auto& dest = p.layouts[tile.layout];
  const auto& src = p.layouts[task.reads.front().layout];
  if (tile.domain != physical::Domain::Host || dest.byte_offset)
    return 0;
  std::uint64_t size = TensorSpan::element_size(dest.element_type);
  for (unsigned axis = dest.rank; axis-- > 0;) {
    if (dest.shape[axis] > 1 &&
        (dest.strides[axis] != static_cast<std::int64_t>(size) ||
         src.strides[axis] != static_cast<std::int64_t>(size)))
      return 0;
    if (!core_internal::checked_multiply(size, dest.shape[axis], &size))
      return 0;
  }
  return size == tile.bytes ? size : 0;
}
}  // namespace ps::execution_internal
