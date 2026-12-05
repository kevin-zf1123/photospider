#include "data/prepared_result_member.hpp"

#include <algorithm>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "data/result_state.hpp"
#include "data/tensor_geometry.hpp"
#include "data/tensor_span_metadata.hpp"
#include "photospider/core/checked_math.hpp"
#include "photospider/core/resource_observation.hpp"

namespace ps::data_internal {
PreparedResultMember::PreparedResultMember(Footprint coverage)
    : coverage_(std::move(coverage)) {}

Result<PreparedResultMember> PreparedResultMember::prepare(
    Footprint coverage, const TensorDescriptor& descriptor, std::size_t count,
    const void* source, GeometryAt geometry_at) {
  using Answer = Result<PreparedResultMember>;
  const auto rank = descriptor.shape.size();
  if (rank == 0 || rank > 8 || !geometry_at)
    return Answer({ErrorCode::InvalidArgument, "invalid prepared geometry"});
  // Aliases point into an immutable page. A surviving tile retains at most
  // this many geometries, independently of the size of the complete result.
  struct Page {
    ResourceLease arrays;
    TensorDescriptor descriptor;
    ResourceVector<TensorSpan::Metadata> entries;
  };
  PreparedResultMember directory(std::move(coverage));
  directory.tiles_.reserve(count);
  std::array<std::uint64_t, 8> checked_shape{};
  std::array<std::int64_t, 8> checked_strides{};
  std::uint64_t checked_offset = 0, checked_bytes = 0;
  for (std::size_t start = 0; start < count;) {
    const auto length = std::min(page_size, count - start);
    auto page = std::allocate_shared<Page>(ResourceAllocator<Page>{});
    if (const auto* root = resource_internal::metadata_budget()) {
      const auto bytes =
          rank * sizeof(std::uint64_t) +
          length * rank * (sizeof(RegionDimension) + 2 * sizeof(std::uint64_t));
      auto admitted = root->reserve(ResourceCapacity::host(bytes, bytes));
      if (!admitted.ok())
        return Answer(admitted.status());
      page->arrays = admitted.take_value();
    }
    page->entries.reserve(length);
    const auto commit = [&](std::size_t bytes) {
      core_internal::ResourceMetadataAccess::commit(page->arrays, bytes);
    };
    page->descriptor = descriptor;
    commit(page->descriptor.shape.capacity() * sizeof(std::uint64_t));
    for (std::size_t i = 0; i < length; ++i) {
      const auto geometry = geometry_at(source, start + i);
      if (geometry.rank != rank)
        return Answer(
            {ErrorCode::InvalidArgument, "prepared tile rank mismatch"});
      auto& entry = page->entries.emplace_back(page->descriptor);
      std::vector<RegionDimension> dims(rank);
      commit(dims.capacity() * sizeof(RegionDimension));
      for (std::size_t a = 0; a < rank; ++a)
        dims[a] = {geometry.origin[a], geometry.shape[a]};
      entry.region = Region(std::move(dims));
      entry.layout.byte_offset = geometry.byte_offset;
      entry.layout.byte_strides.assign(geometry.strides.begin(),
                                       geometry.strides.begin() + rank);
      commit(entry.layout.byte_strides.capacity() * sizeof(std::int64_t));
      entry.layout.origin.assign(geometry.origin.begin(),
                                 geometry.origin.begin() + rank);
      commit(entry.layout.origin.capacity() * sizeof(std::uint64_t));
      // Region offsets and layout origins move together. Equal extents,
      // strides and backing bounds preserve the validated address interval.
      const bool translated =
          (start || i) && geometry.bytes == checked_bytes &&
          geometry.byte_offset == checked_offset &&
          std::equal(checked_shape.begin(), checked_shape.begin() + rank,
                     geometry.shape.begin()) &&
          std::equal(checked_strides.begin(), checked_strides.begin() + rank,
                     geometry.strides.begin());
      auto status =
          translated ? entry.region.validate(descriptor.shape)
                     : validate_tensor_geometry(descriptor, entry.region,
                                                entry.layout, geometry.bytes);
      if (!status.ok())
        return Answer(std::move(status));
      if (!translated) {
        std::copy_n(geometry.shape.begin(), rank, checked_shape.begin());
        std::copy_n(geometry.strides.begin(), rank, checked_strides.begin());
        checked_offset = geometry.byte_offset;
        checked_bytes = geometry.bytes;
      }
      entry.tile_padding = geometry.padded;
      TensorSpan span;
      span.metadata_ =
          std::shared_ptr<const TensorSpan::Metadata>(page, &entry);
      directory.tiles_.push_back({std::move(span), geometry.bytes});
    }
    start += length;
  }
  return Answer(std::move(directory));
}

Status PreparedResultMember::append(const TensorDescriptor& descriptor,
                                    const Region& region,
                                    const StridedLayout& layout,
                                    std::uint64_t bytes, bool padded) {
  auto made =
      TensorSpan::layout_template(descriptor, region, layout, bytes, padded);
  if (!made.ok())
    return made.status();
  tiles_.push_back({made.take_value(), bytes});
  return {};
}

Result<ResultRef> PreparedResultMember::bind_and_seal(
    ResultBuilder builder, const ResourceVector<PreparedResultMember>& members,
    ResourceVector<std::shared_ptr<const CpuStorage>> owners) {
  using Answer = Result<ResultRef>;
  if (!builder.impl_ || members.size() != builder.impl_->schema.tensors.size())
    return Answer(
        {ErrorCode::InvalidArgument, "prepared Result member count mismatch"});
  auto& result = *builder.impl_;
  std::size_t cursor = 0;
  std::uint64_t growth = 0;
  for (std::size_t member = 0; member < members.size(); ++member) {
    const auto& directory = members[member];
    const auto count = directory.tiles_.size();
    if (count > owners.size() - cursor)
      return Answer({ErrorCode::TypeMismatch, "missing prepared Result tiles"});
    if (!count)
      continue;
    const auto per_span =
        sizeof(TensorSpan) +
        directory.coverage_.shape().size() *
            (sizeof(RegionDimension) + 3 * sizeof(std::uint64_t));
    if (!core_internal::checked_multiply_add(per_span, count, growth, &growth))
      return Answer({ErrorCode::ResourceExhausted, "Result metadata overflow"});
    auto work = result.budget.consume({count});
    if (!work.ok())
      return Answer(work);
    auto& backing = result.tensors[member];
    backing.affine.reserve(count);
    for (const auto& tile : directory.tiles_) {
      const auto& owner = owners[cursor++];
      if (!owner || owner->bytes().size() != tile.bytes)
        return Answer(
            {ErrorCode::TypeMismatch, "prepared Result storage size mismatch"});
      auto retained = result.budget.reference(owner);
      if (!retained.ok())
        return Answer(retained.status());
      auto span = tile.span;
      span.storage_ = retained.take_value();
      backing.affine.push_back(std::move(span));
    }
    backing.coverage = directory.coverage_;
    result.revision += count;
  }
  if (cursor != owners.size())
    return Answer({ErrorCode::TypeMismatch, "extra prepared Result tiles"});

  // All owners for this private Result are now known. The sealed Result will
  // never append another tile. Count aliasing across members using the
  // temporary binding vector, which can be discarded after publication.
  std::sort(owners.begin(), owners.end(), [](const auto& a, const auto& b) {
    return std::less<const CpuStorage*>{}(a.get(), b.get());
  });
  const CpuStorage* previous = nullptr;
  for (const auto& owner : owners) {
    if (owner.get() != previous &&
        !core_internal::checked_add(growth, owner->capacity(), &growth))
      return Answer({ErrorCode::ResourceExhausted, "Result capacity overflow"});
    previous = owner.get();
  }
  if (growth) {
    auto admitted = result.image_budget->charge(growth);
    if (!admitted.ok())
      return Answer(admitted);
    // All members share the single sealed Result lifetime.
    result.tensors.front().affine_growth.emplace_back(std::shared_ptr<void>(
        nullptr, [budget = result.image_budget, growth](void*) {
          budget->release(growth);
        }));
  }
  return builder.seal();
}
}  // namespace ps::data_internal
