#pragma once

#include <cstdint>
#include <memory>

#include "photospider/plugin/operation_program.hpp"

namespace ps::plugin_internal {
// Resolve a member of an immutable operation schema. A synchronous batched
// preparation may reuse its validated grid. Each task still checks its own
// tile index, region, input/output signature, and scratch.
PHOTOSPIDER_API Result<TileGrid> preparation_grid(
    const KernelPreparation& query,
    const std::shared_ptr<const SchemaTemplate>& schema, std::uint32_t member);
// A factory may opt into using its own previous CPU binding after proving
// equivalence for this task. The family must be a stable unique identity for
// that binding recipe. Return the borrowed context with release_borrowed_cpu
// only for this query. Without a previous binding construct an owning result.
PHOTOSPIDER_API const void* previous_cpu_binding(const KernelPreparation& query,
                                                 const void* family) noexcept;
PHOTOSPIDER_API void release_borrowed_cpu(const void*) noexcept;
}  // namespace ps::plugin_internal
