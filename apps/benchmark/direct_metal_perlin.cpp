#include "apps/benchmark/direct_metal_perlin.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "common/error.hpp"
#include "photospider/data/result_identity.hpp"
#include "photospider/plugin/fixed_invocation.hpp"
#include "plugins/executors/physical/native_gpu.hpp"

namespace ps::benchmark_internal {
namespace {
using tools::take;
struct PerlinTile {
  PreparedKernel kernel;
  MutableBuffer coordinates, values;
  ps_kernel_layout_v8 source_layout{}, output_layout{};
  ps_kernel_const_view_v8 read{};
  ps_kernel_mutable_view_v8 write{};
  std::uint64_t object = 0, scratch_bytes = 0;
  Region region;
};

ps_kernel_device_timing_v8 dispatch(PerlinTile& tile, MutableBuffer& scratch,
                                    ps_kernel_completion_key_v8 key) {
  struct Completion {
    std::mutex mutex;
    std::condition_variable changed;
    ps_kernel_completion_key_v8 key{};
    ps_kernel_status_v8 status{};
    ps_kernel_device_timing_v8 timing{};
    bool done = false, invalid = false;
    bool matches(ps_kernel_completion_key_v8 other) const {
      return key.run == other.run && key.activation == other.activation &&
             key.submission == other.submission;
    }
  } completion;
  completion.key = key;
  const ps_kernel_completion_v8 sink{
      &completion, key,
      [](void* ctx, ps_kernel_completion_key_v8 k,
         const ps_kernel_status_v8* status) {
        auto& c = *static_cast<Completion*>(ctx);
        std::lock_guard<std::mutex> lock(c.mutex);
        if (!c.matches(k)) {
          c.invalid = true;
          return;
        }
        c.invalid |= !status || c.done;
        if (status)
          c.status = *status;
        c.done = true;
        c.changed.notify_one();
      },
      [](void* ctx, ps_kernel_completion_key_v8 k,
         const ps_kernel_device_timing_v8* d) {
        auto& c = *static_cast<Completion*>(ctx);
        std::lock_guard<std::mutex> lock(c.mutex);
        if (!c.matches(k) || !d || c.timing.clock_domain || c.done)
          c.invalid = true;
        else
          c.timing = *d;
      }};
  ps_kernel_scratch_v8 work{scratch.data(), tile.scratch_bytes,
                            PS_KERNEL_DOMAIN_SHARED_V8, 0};
  ps_kernel_invocation_v8 inv{};
  inv.inputs = &tile.read;
  inv.outputs = &tile.write;
  inv.input_count = inv.output_count = 1;
  inv.input_object_ids = &tile.object;
  inv.scratch = &work;
  inv.scratch_count = 1;
  inv.cancellation = {nullptr, [](const void*) -> std::uint32_t { return 0; }};
  tile.kernel.bind(&inv);
  const auto submitted = tile.kernel.submit(inv, sink);
  if (!submitted.accepted) {
    tools::check(kernel_status(submitted.status));
    throw std::runtime_error("unacknowledged Metal dispatch");
  }
  std::unique_lock<std::mutex> lock(completion.mutex);
  completion.changed.wait(lock, [&] { return completion.done; });
  if (completion.invalid || submitted.accepted != 1 || submitted.reserved)
    throw std::runtime_error("invalid native Perlin completion");
  tools::check(kernel_status(submitted.status));
  tools::check(kernel_status(completion.status));
  return completion.timing;
}

// Visit logical samples in the same row-major order used by pack and
// scatter. A projected/fragmented input may need several backing pieces.
template <class Visitor>
void visit_samples(const ResultRef& result, const ResultDescriptor& facts,
                   const Region& region, unsigned width, Visitor visit) {
  const auto window = take(result.acquire_tensor(facts, 0, region));
  const auto view = window.affine_view();
  std::vector<std::uint64_t> coordinates;
  for (const auto& dim : region.dimensions())
    coordinates.push_back(dim.offset);
  const std::uint8_t* base = nullptr;
  if (view.ok()) {
    const auto& span = view.value();
    base =
        span.storage()->bytes().data() + take(span.byte_address(coordinates));
  } else if (view.status().code != ErrorCode::NotFound) {
    tools::check(view.status());
  }
  auto walk = [&](auto&& self, std::size_t axis,
                  const std::uint8_t* ptr) -> void {
    if (axis == region.rank()) {
      if (ptr) {
        visit(ptr);
      } else {
        std::array<std::uint8_t, 8> sample{};
        tools::check(
            result.read_tensor(facts, 0, coordinates, sample.data(), width));
        visit(sample.data());
      }
      return;
    }
    const auto& dim = region.dimensions()[axis];
    for (std::uint64_t i = 0; i < dim.extent; ++i) {
      coordinates[axis] = dim.offset + i;
      self(self, axis + 1,
           ptr ? ptr + static_cast<std::int64_t>(i) *
                           view.value().layout().byte_strides[axis]
               : nullptr);
    }
  };
  walk(walk, 0, base);
}
std::uint64_t raw_bits(const std::uint8_t* sample, unsigned width) {
  if (width == 4) {
    std::uint32_t bits;
    std::memcpy(&bits, sample, sizeof(bits));
    return bits;
  }
  std::uint64_t bits;
  std::memcpy(&bits, sample, sizeof(bits));
  return bits;
}
void pack_coordinates(const ResultRef& input, const ResultDescriptor& facts,
                      unsigned width, PerlinTile* tile) {
  auto dims = tile->region.dimensions();
  dims.push_back({0, 3});
  auto* dest = tile->coordinates.data();
  visit_samples(input, facts, Region(std::move(dims)), width,
                [&](const auto* sample) {
                  const auto bits = raw_bits(sample, width);
                  std::memcpy(dest, &bits, sizeof(bits));
                  dest += sizeof(bits);
                });
}
}  // namespace

struct DirectMetalPerlin::State {
  std::shared_ptr<ResourceBudget> root = std::make_shared<ResourceBudget>();
  std::shared_ptr<gpu_internal::Device> device =
      gpu_internal::Device::create(root);
  std::vector<PerlinTile> tiles;
  std::vector<MutableBuffer> scratch;
  std::string output_name;
  unsigned output_width = 0;
  std::uint64_t epoch = 0;
};
DirectMetalPerlin::~DirectMetalPerlin() = default;

DirectMetalPerlin::DirectMetalPerlin(const ExecutionPlan& plan,
                                     const ExecutionBindings& bindings,
                                     unsigned credits)
    : state_(std::make_unique<State>()) {
  auto& s = *state_;
  const auto& p = plan.program();
  if (!credits || !s.device || !s.device->available() ||
      s.device->backend() != PS_NATIVE_METAL_V2 || plan.outputs().size() != 1 ||
      plan.calls().size() != 1 || bindings.inputs.size() != 1 ||
      p.blocks.size() != 1 ||
      p.blocks.front().end != physical::EndKind::Return ||
      plan.calls()[0].operation != "noise.perlin2002_3d_v1_strict_gpu")
    throw std::runtime_error(
        "direct Perlin requires its native Metal plan and input");
  s.output_name = plan.outputs().begin()->first;
  const auto& input = bindings.inputs.front().result;
  if (input.schema().tensors.size() != 1)
    throw std::runtime_error("direct Perlin requires one coordinate member");
  const auto& tensor = input.schema().tensors[0];
  const auto input_shape = tensor.sample_shape();
  auto real_width = [](ElementType type) {
    if (type == ElementType::Float32)
      return 4U;
    if (type == ElementType::Float64)
      return 8U;
    throw std::runtime_error("unsupported direct Perlin scalar type");
  };
  const auto width = real_width(tensor.descriptor.element_type);
  s.output_width = real_width(plan.output(s.output_name)
                                  .result_schema->tensors.at(0)
                                  .descriptor.element_type);
  if (input_shape.size() < 2 || input_shape.back() != 3)
    throw std::runtime_error("direct Perlin requires coordinate triples");
  const auto facts = take(input.descriptor());
  auto allocator =
      s.device->allocator(s.root->allocator(), host_page_alignment());
  auto service = s.device->preparation_service();
  std::uint64_t max_scratch = 0;
  // Layout pointers in invocation records refer to these elements.
  const auto output_value =
      p.blocks.front().return_values.at(plan.outputs().begin()->second);
  const auto& expected_tiles = p.values.at(output_value).tiles;
  s.tiles.reserve(expected_tiles.size());
  std::vector<physical::Id> target_tiles;
  for (physical::Id id = 0; id < p.tasks.size(); ++id) {
    const auto& t = p.tasks[id];
    if (p.placements[t.placement].backend != physical::Backend::Gpu)
      continue;
    if (p.kernels.at(t.kernel).symbol != "perlin_metal" ||
        t.reads.size() != 1 || t.writes.size() != 1 ||
        t.successors.size() != 1 || !t.parameters.empty() || t.scratch[0] ||
        t.scratch[1] || !t.scratch[2])
      throw std::runtime_error("unexpected Perlin dispatch");
    const auto& download = p.tasks.at(t.successors.front());
    if (download.kind != physical::TaskKind::Copy ||
        download.reads.size() != 1 ||
        download.reads.front().tile != t.writes.front() ||
        download.writes.size() != 1 || download.successors.size() != 1)
      throw std::runtime_error("unexpected Perlin download");
    const auto& scatter = p.tasks.at(download.successors.front());
    if (p.kernels.at(scatter.kernel).symbol != "perlin_scatter" ||
        scatter.writes.size() != 1 || scatter.reads.size() != 1 ||
        scatter.reads.front().tile != download.writes.front())
      throw std::runtime_error("unexpected Perlin scatter");
    const auto& layout =
        p.layouts.at(p.tiles.at(scatter.writes.front()).layout);
    if (p.tiles.at(scatter.writes.front()).value != output_value)
      throw std::runtime_error(
          "direct Perlin scatter does not produce the selected return");
    target_tiles.push_back(scatter.writes.front());
    const auto& src = p.tiles.at(t.reads.front().tile);
    const auto& dst = p.tiles.at(t.writes.front());
    if (layout.rank + 1 != input_shape.size() ||
        real_width(layout.element_type) != s.output_width)
      throw std::runtime_error("direct Perlin output shape mismatch");
    std::vector<RegionDimension> dimensions;
    for (unsigned axis = 0; axis < layout.rank; ++axis)
      dimensions.push_back({layout.origin[axis], layout.shape[axis]});
    const auto& call = plan.calls().at(t.call);
    auto& tile = s.tiles.emplace_back();
    tile.region = Region(std::move(dimensions));
    const auto count = take(tile.region.element_count());
    if (count > UINT32_MAX || src.bytes != count * 24 || dst.bytes != count * 8)
      throw std::runtime_error("direct Perlin packed byte count mismatch");
    tile.kernel = take(call.prepared->prepare_kernel(
        p, id, call.outputs, &service, s.device, *s.root));
    auto tile_allocator = s.device->allocator(
        s.root->allocator(),
        std::max({static_cast<std::uint64_t>(host_page_alignment()),
                  src.alignment, dst.alignment}));
    tile.coordinates = take(tile_allocator.allocate(src.bytes));
    tile.values = take(tile_allocator.allocate(dst.bytes));
    // Leave a NaN bit pattern before the first verified dispatch. A missed
    // write cannot silently agree with a finite zero in the CPU reference.
    std::memset(tile.values.data(), 0xff, tile.values.size());
    tile.source_layout = kernel_layout(p.layouts.at(t.reads.front().layout));
    tile.output_layout = kernel_layout(p.layouts.at(dst.layout));
    tile.read = {tile.coordinates.data(),
                 src.bytes,
                 0,
                 &tile.source_layout,
                 PS_KERNEL_DOMAIN_SHARED_V8,
                 t.reads.front().port,
                 src.member,
                 0,
                 src.tile_index};
    tile.write = {tile.values.data(),
                  dst.bytes,
                  0,
                  &tile.output_layout,
                  PS_KERNEL_DOMAIN_SHARED_V8,
                  physical::none,
                  dst.member,
                  0,
                  dst.tile_index};
    tile.object = take(data_internal::ResultIdentity::reserve()).id();
    tile.scratch_bytes = t.scratch[2];
    max_scratch = std::max(max_scratch, tile.scratch_bytes);
    pack_coordinates(input, facts, width, &tile);
  }
  std::sort(target_tiles.begin(), target_tiles.end());
  auto expected = expected_tiles;
  std::sort(expected.begin(), expected.end());
  if (target_tiles != expected)
    throw std::runtime_error("direct Perlin output coverage mismatch");
  if (s.tiles.empty())
    throw std::runtime_error("no direct Perlin dispatch");
  for (unsigned i = 0; i < std::min<std::size_t>(credits, s.tiles.size()); ++i)
    s.scratch.push_back(take(allocator.allocate(max_scratch)));
}

MetalMeasurement DirectMetalPerlin::measure() {
  auto& s = *state_;
  std::vector<ps_kernel_device_timing_v8> times(s.tiles.size());
  std::vector<std::future<void>> lanes;
  lanes.reserve(s.scratch.size());
  const auto epoch = ++s.epoch;
  const auto begin = std::chrono::steady_clock::now();
  for (std::size_t lane = 0; lane < s.scratch.size(); ++lane) {
    lanes.push_back(std::async(std::launch::async, [&, lane, epoch] {
      for (std::size_t i = lane; i < s.tiles.size(); i += s.scratch.size())
        times[i] = dispatch(s.tiles[i], s.scratch[lane], {epoch, 1, i + 1});
    }));
  }
  for (auto& lane : lanes)
    lane.get();
  MetalMeasurement result;
  result.wall = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - begin)
                    .count();
  summarize_metal_times(times, &result);
  return result;
}
void DirectMetalPerlin::verify(const ExecutionResult& public_result) const {
  const auto& s = *state_;
  const auto& output = public_result.results.at(
      ResourceString(s.output_name.begin(), s.output_name.end()));
  const auto facts = take(output.descriptor());
  for (const auto& t : s.tiles) {
    const auto* packed = t.values.backing()->bytes().data();
    visit_samples(output, facts, t.region, s.output_width,
                  [&](const auto* sample) {
                    std::uint64_t actual;
                    std::memcpy(&actual, packed, sizeof(actual));
                    if (s.output_width == 4)
                      actual = static_cast<std::uint32_t>(actual);
                    if (actual != raw_bits(sample, s.output_width))
                      throw std::runtime_error("direct Metal Perlin mismatch");
                    packed += sizeof(actual);
                  });
  }
}
}  // namespace ps::benchmark_internal
