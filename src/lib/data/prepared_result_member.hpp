#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "photospider/data/result.hpp"

namespace ps::data_internal {
// An executor-private directory built from a validated Plan. Its templates
// contain immutable span metadata and no Run storage. A freshly constructed,
// unpublished builder can bind the complete member as one transaction.
class PHOTOSPIDER_API PreparedResultMember final {
 public:
  explicit PreparedResultMember(Footprint coverage);
  static constexpr std::size_t page_size = 32;
  // Borrow one physical layout just long enough to copy its validated facts.
  struct Geometry {
    const std::array<std::uint64_t, 8>& origin;
    const std::array<std::uint64_t, 8>& shape;
    const std::array<std::int64_t, 8>& strides;
    std::uint64_t byte_offset, bytes;
    std::uint32_t rank;
    bool padded;
  };
  using GeometryAt = Geometry (*)(const void*, std::size_t);
  static Result<PreparedResultMember> prepare(
      Footprint coverage, const TensorDescriptor& descriptor, std::size_t count,
      const void* source, GeometryAt geometry_at);

  Status append(const TensorDescriptor& descriptor, const Region& region,
                const StridedLayout& layout, std::uint64_t bytes, bool padded);
  // Consumes a fresh, private builder and all flattened owners in member
  // order. A successful bind seals the Result before returning a reference.
  static Result<ResultRef> bind_and_seal(
      ResultBuilder builder,
      const ResourceVector<PreparedResultMember>& members,
      ResourceVector<std::shared_ptr<const CpuStorage>> owners);

 private:
  struct Tile {
    TensorSpan span;
    std::uint64_t bytes;
  };
  Footprint coverage_;
  ResourceVector<Tile> tiles_;
};
}  // namespace ps::data_internal
