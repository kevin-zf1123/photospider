#pragma once

#include <algorithm>
#include <cstdint>

#include "photospider/data/tiles.hpp"

namespace ps::data_internal {
// Decode an in-grid index into caller-owned storage for grid.rank() axes.
// Callers that expose errors check tile_count() before decoding.
inline void tile_region_dimensions(const TileGrid& grid, TileIndex tile,
                                   RegionDimension* dimensions) noexcept {
  const auto column = tile % grid.tile_columns();
  const auto row = (tile / grid.tile_columns()) % grid.tile_rows();
  auto batch = tile / grid.tile_columns() / grid.tile_rows();
  for (std::uint32_t axis = 0; axis < grid.rank(); ++axis)
    dimensions[axis] = {0, grid.shape()[axis]};
  for (std::uint32_t axis = grid.rank(); axis-- > 0;) {
    if (!(grid.batch_axis_mask() & (1U << axis)))
      continue;
    dimensions[axis] = {batch % grid.shape()[axis], 1};
    batch /= grid.shape()[axis];
  }
  const auto height = row * grid.tile_extent();
  const auto width = column * grid.tile_extent();
  if (grid.height_axis() < grid.rank())
    dimensions[grid.height_axis()] = {
        height, std::min(grid.tile_extent(),
                         grid.shape()[grid.height_axis()] - height)};
  if (grid.width_axis() < grid.rank())
    dimensions[grid.width_axis()] = {
        width,
        std::min(grid.tile_extent(), grid.shape()[grid.width_axis()] - width)};
}
}  // namespace ps::data_internal
