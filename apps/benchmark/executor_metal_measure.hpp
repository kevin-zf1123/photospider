#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

#include "common/error.hpp"
#include "photospider/execution/execution.hpp"

namespace ps::benchmark_internal {
// The Perlin lowering submits one compute dispatch per Metal command buffer.
// Native timestamps bracket the command on the GPU's clock. Host packing and
// both shared-memory COPY stages have separate host clock observations.
struct MetalMeasurement {
  std::uint64_t wall = 0, callback = 0, gpu_active = 0, gpu_sum = 0;
  std::uint64_t gpu_span = 0;
  std::uint64_t copy_bytes = 0, cpu_copy_ns = 0, cpu_kernel_ns = 0;
  unsigned dispatches = 0, peak_inflight = 0, overlapping_commands = 0;
  ExecutionResult result;
};
inline void summarize_metal_times(
    const std::vector<ps_kernel_device_timing_v8>& times,
    MetalMeasurement* sample) {
  if (times.empty())
    throw std::runtime_error("no timed Metal dispatches");
  const auto instance = times.front().clock_instance;
  std::vector<std::pair<std::uint64_t, int>> events;
  events.reserve(2 * times.size());
  for (const auto& d : times) {
    if (d.clock_domain != PS_KERNEL_CLOCK_METAL_MACH_NS_V8 || !instance ||
        d.clock_instance != instance || d.valid_bits != 64 ||
        d.tick_period_ns != 1.0 || !d.begin_tick || d.begin_tick >= d.end_tick)
      throw std::runtime_error(
          "missing or incompatible Metal compute timestamps");
    events.emplace_back(d.begin_tick, 1);
    events.emplace_back(d.end_tick, -1);
    sample->gpu_sum += d.end_tick - d.begin_tick;
  }
  // End events precede starts at an identical tick (half-open intervals).
  std::sort(events.begin(), events.end());
  auto last = events.front().first;
  int active = 0;
  for (const auto& change : events) {
    if (active)
      sample->gpu_active += change.first - last;
    active += change.second;
    sample->overlapping_commands =
        std::max(sample->overlapping_commands, static_cast<unsigned>(active));
    last = change.first;
  }
  sample->dispatches = times.size();
  sample->gpu_span = last - events.front().first;
}
inline MetalMeasurement measure_metal(ExecutionContext* context,
                                      const ExecutionPlan& plan,
                                      const PreparedPlan& prepared,
                                      const ExecutionBindings& bindings,
                                      unsigned workers, bool trace) {
  MetalMeasurement sample;
  const auto& p = plan.program();
  ExecutionOptions options;
  options.maximum_parallelism = workers;
  options.maximum_work = UINT64_MAX;
  options.trace_capacity = trace ? p.tasks.size() : 0;
  using Clock = std::chrono::steady_clock;
  Clock::time_point begin;
  auto elapsed = [&] {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() -
                                                                begin)
        .count();
  };
  options.on_call_retired = [&](const CallRecord& record) {
    if (record.outcome != CallOutcome::Succeeded)
      throw std::runtime_error("GPU call failed");
    sample.callback = elapsed();
  };
  begin = Clock::now();
  PreparedPlan fresh;
  if (!prepared.valid())
    fresh = tools::take(context->prepare(plan));
  auto handle = tools::take(context->submit(prepared.valid() ? prepared : fresh,
                                            bindings, {}, options));
  sample.result = tools::take(handle.join());
  sample.wall = elapsed();
  if (!sample.callback)
    throw std::runtime_error("GPU callback missing");
  if (!trace)
    return sample;
  if (sample.result.diagnostics.dropped_task_timings)
    throw std::runtime_error("dropped Metal task intervals");
  sample.peak_inflight =
      sample.result.diagnostics
          .backends[static_cast<unsigned>(physical::Backend::Gpu)]
          .peak_inflight;
  std::vector<bool> seen(p.tasks.size());
  std::vector<ExecutionTaskTiming> timings(p.tasks.size());
  if (handle.observation().copy_task_timings(timings.data(), timings.size()) !=
      timings.size())
    throw std::runtime_error("incomplete GPU trace");
  std::vector<ps_kernel_device_timing_v8> times;
  for (const auto& t : timings) {
    const auto& task = p.tasks.at(t.task);
    if (seen[t.task] || p.placements.at(task.placement).backend != t.backend)
      throw std::runtime_error("duplicate or mismatched Metal trace task");
    seen[t.task] = true;
    if (t.status != ErrorCode::Ok)
      throw std::runtime_error("unsuccessful task in GPU trace");
    if (t.backend != physical::Backend::Gpu) {
      if (t.completion_ns < t.cpu_start_ns)
        throw std::runtime_error("invalid CPU trace");
      const auto ns = t.completion_ns - t.cpu_start_ns;
      if (task.kind == physical::TaskKind::Copy) {
        sample.copy_bytes += t.copy_bytes;
        sample.cpu_copy_ns += ns;
      } else {
        sample.cpu_kernel_ns += ns;
      }
      continue;
    }
    if (p.kernels.at(task.kernel).symbol != "perlin_metal")
      throw std::runtime_error("unexpected native GPU symbol");
    times.push_back(t.device);
  }
  summarize_metal_times(times, &sample);
  return sample;
}
}  // namespace ps::benchmark_internal
