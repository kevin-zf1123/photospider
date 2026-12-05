#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "photospider/data/result.hpp"
#include "photospider/data/tiles.hpp"

namespace ps::execution_internal {
class ResultWindowAccess final {
 public:
  // Combines windows for one exact, fully covered Region with matching Result
  // schema, slot, and accounting Root. It charges that Root for coverage
  // validation and piece indexing, and observes cancellation. The returned
  // window retains each original owner/lease and exposes their backing pieces
  // without copying payload samples; it does not create a synthetic Result
  // identity. Callers must still hold authorization for every source piece.
  static Result<ResultTensorReadWindow> compose(
      const ResourceBudget& budget, const Region& region,
      ResourceVector<ResultTensorReadWindow> windows,
      const CancellationToken& cancellation);
  static Status index(ResultTensorReadWindow& window);
  static Result<std::size_t> find(const ResultTensorReadWindow& window,
                                  const std::vector<std::uint64_t>& at);
  static Result<std::uint64_t> read_work(const ResultTensorReadWindow& window);
  // Visits disjoint Need-authorized pieces without reading samples. False
  // means there is no smaller backing partition; borrowed regions cannot
  // escape.
  static Result<bool> visit_backing_regions(
      const ResultTensorReadWindow& window, const ResourceBudget& budget,
      const std::function<Status(const Region&)>& visitor);
  static Result<ResultTensorReadWindow> replace_backing(
      ResultTensorReadWindow window, TensorSpan backing,
      ResourceLease metadata = {});
  // Compare both the concrete publication and captured permissions. A weak
  // validation key can expire while another view of the object remains live.
  static bool same_view(const WeakResultRef& known,
                        const ResultRef& current) noexcept {
    return current.impl_ && !known.impl_.owner_before(current.impl_) &&
           !current.impl_.owner_before(known.impl_) &&
           !known.captured_.owner_before(current.captured_) &&
           !current.captured_.owner_before(known.captured_);
  }
  static std::shared_ptr<const CpuStorage> indexed_host_storage(
      const ResultRef& sealed, std::uint32_t member, std::uint64_t tile);
  // Charge the original Result root for one previously indexed binding
  // lookup. The caller has already matched the same sealed publication.
  static Status charge_binding_lookup(const ResultRef& result,
                                      std::size_t rank);
  struct SealedMember {
    const TensorSpan* spans = nullptr;
    std::size_t count = 0;
    const TensorSpan* match(std::uint64_t index,
                            const TileGrid& declared_grid) const noexcept;
  };
  // Borrow the immutable affine directory of this exact sealed revision.
  // The caller must retain result for the duration of every directory read.
  static SealedMember sealed_member(const ResultRef& result,
                                    const ResultDescriptor& facts,
                                    std::uint32_t member);
  // Bind an exact tile of the current sealed snapshot. Other publications and
  // earlier captures use the checked window path, including coverage clipping.
  static Result<TensorSpan> binding_span(const ResultRef& result,
                                         const ResultDescriptor& facts,
                                         std::uint32_t member,
                                         std::uint64_t index,
                                         const Region& region,
                                         bool* indexed = nullptr);
  static Result<TensorSpan> affine(const ResultTensorReadWindow& window);
  static Result<std::optional<TensorSpan>> input_view(
      const ResultTensorReadWindow& window, const FootprintLimits& limits);
};
}  // namespace ps::execution_internal
