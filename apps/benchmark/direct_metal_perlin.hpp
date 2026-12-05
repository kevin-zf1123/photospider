#pragma once

#include <memory>

#include "apps/benchmark/executor_metal_measure.hpp"

namespace ps::benchmark_internal {
// Independent, resident dispatch of the production Perlin kernel.
// Input packing and pipeline preparation happen before the timed submissions.
class DirectMetalPerlin final {
 public:
  DirectMetalPerlin(const ExecutionPlan& plan,
                    const ExecutionBindings& bindings, unsigned credits);
  ~DirectMetalPerlin();
  MetalMeasurement measure();
  void verify(const ExecutionResult& public_result) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace ps::benchmark_internal
