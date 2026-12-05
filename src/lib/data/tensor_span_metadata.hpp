#pragma once

#include "photospider/core/resources.hpp"
#include "photospider/data/tensor_span.hpp"

namespace ps {
struct TensorSpan::Metadata {
  explicit Metadata(const TensorDescriptor& owner) noexcept
      : descriptor(owner) {}
  const TensorDescriptor& descriptor;
  Region region;
  StridedLayout layout;
  bool tile_padding = false;
};
}  // namespace ps
