#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "apps/benchmark/executor_metal_measure.hpp"
#if defined(PHOTOSPIDER_BENCH_METAL)
#include "apps/benchmark/direct_metal_perlin.hpp"
#endif
#include "apps/benchmark/bound_host_call.hpp"
#include "common/codec.hpp"
#include "common/environment.hpp"
#include "common/error.hpp"
#include "common/options.hpp"
#include "photospider/core/callback_environment.hpp"
#include "photospider/data/result_identity.hpp"
#include "photospider/ops/registry.hpp"
#include "photospider/photospider.hpp"
#include "psc/dag_io.hpp"
#include "psx/bindings_io.hpp"
#include "sdk/operation/benchmark_cpu_entry.hpp"

namespace {
using ps::tools::check;
using ps::tools::take;
using Clock = std::chrono::steady_clock;
using Id = ps::physical::Id;
const char* stage = "registry";

std::uint64_t time_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             Clock::now().time_since_epoch())
      .count();
}

struct Invocation {
  ps::PreparedKernel kernel;
  ps::benchmark_internal::CpuEntry entry;
  std::vector<ps_kernel_const_view_v8> reads;
  std::vector<std::uint64_t> identities;
  std::vector<ps_kernel_mutable_view_v8> writes;
  ps_kernel_invocation_v9 call{};
  ps_kernel_scratch_v8 scratch{};
  bool copy = false;

  void copy_samples() const {
    const auto& from = reads.front();
    const auto& to = writes.front();
    const auto width = ps::TensorSpan::element_size(
        static_cast<ps::ElementType>(to.layout->element_type));
    auto* dest = static_cast<std::uint8_t*>(to.allocation) + to.byte_offset;
    const auto* source =
        static_cast<const std::uint8_t*>(from.allocation) + from.byte_offset;
    unsigned outer = to.layout->rank;
    std::uint64_t contiguous = width;
    while (outer &&
           to.layout->strides[outer - 1] ==
               static_cast<std::int64_t>(contiguous) &&
           from.layout->strides[outer - 1] ==
               static_cast<std::int64_t>(contiguous)) {
      contiguous *= to.layout->shape[--outer];
    }
    auto transfer = [&](auto&& visit, unsigned axis, std::uint8_t* d,
                        const std::uint8_t* b) -> void {
      if (axis == outer) {
        std::memcpy(d, b, contiguous);
        return;
      }
      for (std::uint64_t i = 0; i < to.layout->shape[axis]; ++i)
        visit(visit, axis + 1,
              d + static_cast<std::int64_t>(i) * to.layout->strides[axis],
              b + static_cast<std::int64_t>(i) * from.layout->strides[axis]);
    };
    transfer(transfer, 0, dest, source);
  }
};

// Enabled only for the accounting probe. Timed direct callbacks keep the
// ordinary no-op service so these atomics never enter the timing denominator.
struct WorkRequests {
  std::atomic<std::uint64_t> calls{0}, zero{0}, work{0}, stages{0};
  static ps_kernel_status_v8 charge(void* context, std::uint64_t amount,
                                    std::uint64_t stages) noexcept {
    auto& c = *static_cast<WorkRequests*>(context);
    if (c.calls.fetch_add(1, std::memory_order_relaxed) == UINT64_MAX ||
        c.work.fetch_add(amount, std::memory_order_relaxed) >
            UINT64_MAX - amount ||
        c.stages.fetch_add(stages, std::memory_order_relaxed) >
            UINT64_MAX - stages)
      return ps::kernel_failure(ps::ErrorCode::ResourceExhausted,
                                "work counter overflow");
    if (!amount && !stages)
      c.zero.fetch_add(1, std::memory_order_relaxed);
    return {};
  }
};
// CPU tasks use the same layouts and prepared numerical entry as
// the executor. Inputs, output pages, and one scratch allocation per lane are
// ready before timing. Unsupported plan shapes produce no numerical ratio.
class DirectCpu {
 public:
  DirectCpu(const ps::ExecutionPlan& plan, const ps::ExecutionBindings& inputs,
            unsigned workers, WorkRequests* counters = nullptr)
      : plan_(plan) {
    const auto& p = plan.program();
    if (p.blocks.size() != 1 || p.calls.empty() || p.tasks.empty() ||
        std::any_of(plan.calls().begin(), plan.calls().end(),
                    [](const auto& c) {
                      return !c.prepared->traits().side_effect_free;
                    }))
      throw std::runtime_error(
          "direct reference needs a side-effect-free scheduling block");
    ps::BufferAllocator allocator;
    outputs_.resize(p.tiles.size());
    sources_.resize(p.tiles.size());
    for (std::size_t i = 0; i < p.inputs.size(); ++i) {
      const auto& value = p.values.at(p.inputs[i]);
      if (value.input_layout != ps::physical::InputLayout::DirectTiles)
        throw std::runtime_error("direct reference needs direct inputs");
      const auto& name = plan.input_declarations().at(i).name;
      auto found =
          std::find_if(inputs.inputs.begin(), inputs.inputs.end(),
                       [&](const auto& item) { return item.name == name; });
      if (found == inputs.inputs.end())
        throw std::runtime_error("missing input");
      const auto descriptor = take(found->result.descriptor());
      for (auto id : value.tiles) {
        const auto& tile = p.tiles.at(id);
        auto region = take(
            plan.input_tile_grids()[i][tile.member].region(tile.tile_index));
        auto window =
            take(found->result.acquire_tensor(descriptor, tile.member, region));
        sources_[id] = take(window.affine_view());
      }
    }
    for (const auto& layout : p.layouts)
      layouts_.push_back(ps::kernel_layout(layout));
    tasks_.resize(p.tasks.size());
    std::uint64_t max_scratch = 0;
    // Allocate every intermediate first. Physical table order need not be
    // topological; predecessor edges determine the direct replay order.
    std::vector<std::uint64_t> objects(p.values.size());
    for (std::size_t i = 0; i < p.tiles.size(); ++i) {
      const auto& tile = p.tiles[i];
      if (tile.producer == ps::physical::none)
        continue;
      outputs_[i] =
          take(allocator.allocate_aligned(tile.bytes, tile.alignment));
      std::memset(outputs_[i].data(), 0, outputs_[i].size());
      if (!objects[tile.value])
        objects[tile.value] =
            take(ps::data_internal::ResultIdentity::reserve()).id();
    }
    std::vector<std::size_t> pending(p.tasks.size());
    std::vector<Id> ready;
    for (Id i = 0; i < p.tasks.size(); ++i) {
      pending[i] = p.tasks[i].predecessors.size();
      if (!pending[i])
        ready.push_back(i);
    }
    std::size_t scheduled = 0;
    while (!ready.empty()) {
      scheduled += ready.size();
      levels_.push_back(std::move(ready));
      ready.clear();
      for (auto id : levels_.back())
        for (auto successor : p.tasks[id].successors)
          if (!--pending[successor])
            ready.push_back(successor);
    }
    if (scheduled != p.tasks.size())
      throw std::runtime_error("invalid direct replay graph");
    for (Id id = 0; id < tasks_.size(); ++id) {
      const auto& t = p.tasks[id];
      if (t.kind == ps::physical::TaskKind::Effect ||
          t.call == ps::physical::none || t.scratch[1] || t.scratch[2] ||
          p.placements[t.placement].domain != ps::physical::Domain::Host ||
          p.placements[t.placement].backend != ps::physical::Backend::Cpu)
        throw std::runtime_error(
            "direct reference needs a single-call Host CPU graph");
      auto& item = tasks_[id];
      const auto& call = plan.calls().at(t.call);
      item.copy = t.kind == ps::physical::TaskKind::Copy;
      if (!item.copy)
        item.kernel = take(call.prepared->prepare_kernel(p, id, call.outputs));
      item.entry = ps::benchmark_internal::CpuEntry::from(item.kernel);
      if (!item.copy && !item.entry.legacy && !item.entry.work)
        throw std::runtime_error("missing CPU callback");
      for (const auto& read : t.reads) {
        const auto& tile = p.tiles.at(read.tile);
        if (tile.producer != ps::physical::none) {
          item.reads.push_back({outputs_[read.tile].data(), tile.bytes,
                                p.layouts[read.layout].byte_offset,
                                &layouts_[read.layout],
                                PS_KERNEL_DOMAIN_HOST_V8, read.port,
                                tile.member, 0, tile.tile_index});
          item.identities.push_back(objects[tile.value]);
          continue;
        }
        const auto& input = sources_.at(read.tile);
        if (!input.valid())
          throw std::runtime_error("unbound direct input");
        const auto& layout = p.layouts.at(read.layout);
        const auto offset =
            take(input.byte_address(layout.origin.data(), layout.rank));
        auto bytes = input.storage()->bytes();
        if (offset < layout.byte_offset ||
            offset - layout.byte_offset > bytes.size() ||
            tile.bytes > bytes.size() - (offset - layout.byte_offset))
          throw std::runtime_error("direct input byte range");
        const auto* base = bytes.data() + (offset - layout.byte_offset);
        item.reads.push_back({base, tile.bytes, layout.byte_offset,
                              &layouts_[read.layout], PS_KERNEL_DOMAIN_HOST_V8,
                              read.port, tile.member, 0, tile.tile_index});
        const auto& declaration =
            plan.input_declarations().at(p.values.at(tile.value).owner);
        const auto owner =
            std::find_if(inputs.inputs.begin(), inputs.inputs.end(),
                         [&](const auto& binding) {
                           return binding.name == declaration.name;
                         });
        if (owner == inputs.inputs.end())
          throw std::runtime_error("missing direct identity");
        item.identities.push_back(owner->result.object_id());
      }
      for (auto write : t.writes) {
        const auto& tile = p.tiles[write];
        auto port =
            std::find(call.outputs.begin(), call.outputs.end(), tile.value);
        auto& dest = outputs_[write];
        auto index = port == call.outputs.end()
                         ? ps::physical::none
                         : static_cast<Id>(port - call.outputs.begin());
        item.writes.push_back({dest.data(), tile.bytes,
                               p.layouts[tile.layout].byte_offset,
                               &layouts_[tile.layout], PS_KERNEL_DOMAIN_HOST_V8,
                               index, tile.member, 0, tile.tile_index});
      }
      auto& v = item.call.views;
      v.inputs = item.reads.data();
      v.input_count = item.reads.size();
      v.input_object_ids = item.identities.data();
      v.outputs = item.writes.data();
      v.output_count = item.writes.size();
      v.parameters = t.parameters.data();
      v.parameter_bytes = t.parameters.size();
      v.cancellation = {nullptr,
                        [](const void*) -> std::uint32_t { return 0; }};
      if (t.scratch[0]) {
        v.scratch = &item.scratch;
        v.scratch_count = 1;
        item.scratch.bytes = t.scratch[0];
        max_scratch = std::max(max_scratch, t.scratch[0]);
      }
      item.call.work = {nullptr, [](void*, std::uint64_t, std::uint64_t) {
                          return ps_kernel_status_v8{};
                        }};
      if (counters)
        item.call.work = {counters, WorkRequests::charge};
      if (!item.copy)
        item.kernel.bind(&item.call);
    }
    const auto count = std::min<std::size_t>(tasks_.size(), workers);
    lanes_.resize(count);
    for (std::size_t n = 0; n < count; ++n) {
      if (max_scratch)
        lanes_[n].scratch = take(
            allocator.allocate_aligned(max_scratch, ps::host_page_alignment()));
    }
    call_levels_.resize(p.calls.size());
    if (p.calls.size() > 1) {
      // A call measured by itself retains only its intra-call predecessors.
      // Its external inputs are the already computed intermediate buffers.
      std::vector<unsigned> depths(p.tasks.size());
      for (const auto& level : levels_)
        for (auto id : level) {
          const auto& task = p.tasks[id];
          auto& depth = depths[id];
          for (auto pred : task.predecessors)
            if (p.tasks[pred].call == task.call)
              depth = std::max(depth, 1 + depths[pred]);
          auto& local = call_levels_[task.call];
          if (local.size() <= depth)
            local.resize(depth + 1);
          local[depth].push_back(id);
        }
    }
    if (count > 1) {
      try {
        for (std::size_t i = 0; i < count; ++i)
          threads_.emplace_back([this, i] { serve(i); });
      } catch (...) {
        stop();
        throw;
      }
    }
  }
  ~DirectCpu() { stop(); }
  struct Measurement {
    std::uint64_t compute_ns = 0, start_spread_ns = 0, elapsed_ns = 0;
  };
  std::size_t levels() const noexcept { return levels_.size(); }
  Measurement measure(Id call = ps::physical::none) {
    const auto& levels =
        (call == ps::physical::none || call_levels_.size() == 1)
            ? levels_
            : call_levels_.at(call);
    Measurement total;
    for (const auto& level : levels) {
      current_level_ = &level;
      auto phase = measure_level();
      total.compute_ns += phase.compute_ns;
      total.elapsed_ns += phase.elapsed_ns;
      total.start_spread_ns =
          std::max(total.start_spread_ns, phase.start_spread_ns);
    }
    return total;
  }
  Measurement measure_level() {
    if (lanes_.size() == 1) {
      invoke(0);
    } else {
      std::unique_lock<std::mutex> lock(mutex_);
      remaining_ = lanes_.size();
      ++epoch_;
      changed_.notify_all();
      changed_.wait(lock, [this] { return remaining_ == 0; });
    }
    auto begin = UINT64_MAX, latest = std::uint64_t{}, end = std::uint64_t{};
    Measurement sample;
    for (std::size_t n = 0; n < std::min(lanes_.size(), current_level_->size());
         ++n) {
      const auto& l = lanes_[n];
      check(ps::kernel_status(l.status));
      begin = std::min(begin, l.begin);
      latest = std::max(latest, l.begin);
      end = std::max(end, l.end);
      sample.compute_ns = std::max(sample.compute_ns, l.kernel_ns);
    }
    sample.start_spread_ns = latest - begin;
    sample.elapsed_ns = end - begin;
    return sample;
  }
  void verify_borrowed(const ps_kernel_const_view_v8* borrowed,
                       std::size_t count) const {
    const auto& p = plan_.program();
    const auto& task = p.tasks.front();
    const auto& call = plan_.calls().front();
    std::size_t seen = 0;
    for (auto id : task.writes) {
      const auto& tile = p.tiles[id];
      const auto& l = p.layouts[tile.layout];
      const bool requested = std::any_of(
          plan_.outputs().begin(), plan_.outputs().end(),
          [&](const auto& named) {
            if (p.blocks.front().return_values[named.second] != tile.value)
              return false;
            const auto& members =
                plan_.output_requests().at(named.first).members;
            const auto member = members.find(tile.member);
            return member != members.end() &&
                   member->second.contains(tile.tile_index);
          });
      if (!requested)
        continue;
      if (seen >= count)
        throw std::runtime_error("missing borrowed tile");
      const auto& v = borrowed[seen++];
      if (v.port >= call.outputs.size() || call.outputs[v.port] != tile.value ||
          v.member != tile.member || v.tile_index != tile.tile_index ||
          v.bytes != tile.bytes || v.byte_offset != l.byte_offset)
        throw std::runtime_error("incorrect borrowed tile");
      auto* actual =
          static_cast<const std::uint8_t*>(v.allocation) + v.byte_offset;
      auto* expected = outputs_[id].backing()->bytes().data() + l.byte_offset;
      compare_tile(l, actual, expected, v.layout->strides);
    }
    if (seen != count)
      throw std::runtime_error("unexpected borrowed tile");
  }
  void verify(const ps::ExecutionResult& result) const {
    const auto& p = plan_.program();
    for (const auto& output : plan_.outputs()) {
      const auto& r = result.results.at(
          ps::ResourceString(output.first.begin(), output.first.end()));
      const auto facts = take(r.descriptor());
      const auto& value = p.values[p.blocks[0].return_values.at(output.second)];
      const auto& requested = plan_.output_requests().at(output.first).members;
      for (auto id : value.tiles) {
        const auto& tile = p.tiles[id];
        const auto member = requested.find(tile.member);
        if (member == requested.end() ||
            !member->second.contains(tile.tile_index))
          continue;
        const auto& l = p.layouts[tile.layout];
        auto grid = take(
            ps::TileGrid::from_schema(r.schema(), p.tile_extent, tile.member));
        auto region = take(grid.region(tile.tile_index));
        auto window = take(r.acquire_tensor(facts, tile.member, region));
        auto span = take(window.affine_view());
        auto offset = take(span.byte_address(l.origin.data(), l.rank));
        const auto* actual = span.storage()->bytes().data() + offset;
        const auto* expected =
            outputs_[id].backing()->bytes().data() + l.byte_offset;
        compare_tile(l, actual, expected, span.layout().byte_strides.data());
      }
    }
  }

 private:
  static void compare_tile(const ps::physical::Layout& l,
                           const std::uint8_t* actual,
                           const std::uint8_t* expected,
                           const std::int64_t* strides) {
    const auto width = ps::TensorSpan::element_size(l.element_type);
    auto compare = [&](auto&& step, unsigned axis, const std::uint8_t* a,
                       const std::uint8_t* b) -> void {
      if (axis == l.rank) {
        if (std::memcmp(a, b, width))
          throw std::runtime_error("direct output mismatch");
        return;
      }
      auto stride = strides[axis];
      if (axis + 1 == l.rank && stride == static_cast<std::int64_t>(width) &&
          stride == l.strides[axis]) {
        if (std::memcmp(a, b, width * l.shape[axis]))
          throw std::runtime_error("direct row mismatch");
      } else {
        for (std::uint64_t i = 0; i < l.shape[axis]; ++i)
          step(step, axis + 1, a + static_cast<std::int64_t>(i) * stride,
               b + static_cast<std::int64_t>(i) * l.strides[axis]);
      }
    };
    compare(compare, 0, actual, expected);
  }
  struct Lane {
    ps::MutableBuffer scratch;
    std::uint64_t begin = 0, end = 0, kernel_ns = 0;
    ps_kernel_status_v8 status{};
  };
  void invoke(std::size_t lane) {
    auto& l = lanes_[lane];
    l.kernel_ns = 0;
    l.begin = time_ns();
    const auto& level = *current_level_;
    for (std::size_t i = lane; i < level.size(); i += lanes_.size()) {
      auto& task = tasks_[level[i]];
      if (task.scratch.bytes)
        task.scratch.allocation = l.scratch.data();
      ps::core_internal::CallbackEnvironment environment;
      if (!environment.active()) {
        l.status = ps::kernel_failure(ps::ErrorCode::OperationFailed,
                                      "direct floating environment");
        break;
      }
      l.status = ps::kernel_failure(ps::ErrorCode::OperationFailed,
                                    "missing callback status");
      const auto begin = time_ns();
      try {
        if (task.copy) {
          task.copy_samples();
          l.status = {};
        } else if (task.entry.work) {
          task.entry.work(&task.call, &l.status);
        } else {
          task.entry.legacy(&task.call.views, &l.status);
        }
      } catch (...) {
        l.status = ps::kernel_failure(ps::ErrorCode::OperationFailed,
                                      "direct kernel threw");
      }
      l.kernel_ns += time_ns() - begin;
      if (l.status.code)
        break;
    }
    l.end = time_ns();
  }
  void serve(std::size_t lane) {
    unsigned seen = 0;
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      changed_.wait(lock, [&] { return closed_ || epoch_ != seen; });
      if (closed_)
        return;
      seen = epoch_;
      lock.unlock();
      invoke(lane);
      lock.lock();
      if (!--remaining_)
        changed_.notify_all();
    }
  }
  void stop() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      closed_ = true;
    }
    changed_.notify_all();
    for (auto& t : threads_)
      t.join();
  }
  const ps::ExecutionPlan& plan_;
  std::vector<ps_kernel_layout_v8> layouts_;
  std::vector<ps::TensorSpan> sources_;
  std::vector<ps::MutableBuffer> outputs_;
  std::vector<Invocation> tasks_;
  std::vector<std::vector<Id>> levels_;
  std::vector<std::vector<std::vector<Id>>> call_levels_;
  const std::vector<Id>* current_level_ = nullptr;
  std::vector<Lane> lanes_;
  std::mutex mutex_;
  std::condition_variable changed_;
  bool closed_ = false;
  unsigned epoch_ = 0;
  std::size_t remaining_ = 0;
  std::vector<std::thread> threads_;
};
// Compare one requested output tile on an idle context and immediately after
// submission of the full image on the same context. Time includes the public
// callback, independently owned result and join in both cases.
void measure_roi_contention(ps::ExecutionContext& context,
                            const ps::PreparedPlan& full,
                            const ps::ExecutionBindings& full_bindings,
                            const ps::ExecutionPlan& plan,
                            const ps::ExecutionBindings& foreground_bindings,
                            unsigned workers, unsigned samples,
                            const ps::ExecutionPlan* cpu_oracle,
                            unsigned wait_credits, bool report_geometry) {
  if (plan.outputs().size() != 1 || plan.calls().size() != 1)
    throw std::runtime_error(
        "ROI measurement requires one call and one named output");
  if (wait_credits) {
    const auto& program = full.plan().program();
    const auto dispatches = std::count_if(
        program.tasks.begin(), program.tasks.end(), [&](const auto& task) {
          return program.placements.at(task.placement).backend ==
                 ps::physical::Backend::Gpu;
        });
    if (!dispatches)
      throw std::runtime_error("selected plan has no GPU work");
    wait_credits = std::min(wait_credits, static_cast<unsigned>(dispatches));
  }
  const auto& name = plan.outputs().begin()->first;
  const auto& requested = plan.output_requests().at(name).members;
  if (requested.size() != 1 || requested.begin()->second.size() < 2)
    throw std::runtime_error("ROI measurement requires a tiled output member");
  const auto tile = requested.begin()->second.at(0);
  const auto& grid = plan.output(name).tile_grids.at(requested.begin()->first);
  const auto elements = take(take(grid.region(tile)).element_count());
  ps::TileRequest selection;
  selection.members.emplace(
      requested.begin()->first,
      take(
          ps::TileSet::range(take(context.resource_budget()), tile, tile + 1)));
  auto selected = take(plan.select_outputs({{name, selection}}));
  auto roi = take(context.prepare(selected));
  auto reference_plan =
      cpu_oracle ? take(cpu_oracle->select_outputs({{name, selection}}))
                 : selected;
  DirectCpu reference(reference_plan, foreground_bindings, workers);
  reference.measure();
  for (int r = -3; r < static_cast<int>(samples); ++r) {
    std::uint64_t roi_wall[2]{}, roi_callback[2]{}, pair_wall = 0;
    bool background_callback_pending = false;
    unsigned observed_credits = 0;
    for (int pass = 0; pass < 2; ++pass) {
      const bool busy = (r % 2 != 0) != (pass != 0);
      auto retired = std::make_shared<std::atomic<bool>>(false);
      ps::ExecutionOptions options;
      options.maximum_parallelism = workers;
      options.maximum_work = UINT64_MAX;
      ps::RunHandle background;
      std::uint64_t bg_begin = 0;
      if (busy) {
        options.on_call_retired = [retired](const auto&) {
          retired->store(true, std::memory_order_release);
        };
        bg_begin = time_ns();
        background = take(context.submit(full, full_bindings, {}, options));
        if (wait_credits) {
          const auto observation = background.observation();
          const auto deadline = Clock::now() + std::chrono::seconds(30);
          // This is the last coordinator-published submission count. A device
          // command may finish before the coordinator consumes its completion.
          do {
            observed_credits =
                observation.snapshot()
                    .backends[static_cast<unsigned>(ps::physical::Backend::Gpu)]
                    .inflight;
            if (observed_credits >= wait_credits)
              break;
            if (retired->load(std::memory_order_acquire) ||
                Clock::now() >= deadline)
              throw std::runtime_error(
                  "full Run did not report the requested in-flight "
                  "submissions");
            std::this_thread::sleep_for(std::chrono::microseconds(100));
          } while (true);
        }
      }
      std::uint64_t begin = 0;
      options.on_call_retired = [&](const auto& record) {
        if (record.outcome != ps::CallOutcome::Succeeded)
          throw std::runtime_error("ROI callback failed");
        roi_callback[busy] = time_ns() - begin;
      };
      begin = time_ns();
      if (busy)
        background_callback_pending = !retired->load(std::memory_order_acquire);
      if (busy && wait_credits && report_geometry &&
          !background_callback_pending)
        throw std::runtime_error(
            "background callback completed before foreground submit");
      auto run = take(context.submit(roi, foreground_bindings, {}, options));
      auto result = take(run.join());
      roi_wall[busy] = time_ns() - begin;
      if (busy) {
        take(background.join());
        pair_wall = time_ns() - bg_begin;
      }
      if (!roi_callback[busy])
        throw std::runtime_error("missing ROI retirement");
      if (r == -1 || r + 1 == static_cast<int>(samples))
        reference.verify(result);
    }
    if (r >= 0) {
      std::cout << r << "," << roi_callback[0] << "," << roi_wall[0] << ","
                << roi_callback[1] << "," << roi_wall[1] << "," << pair_wall
                << "," << background_callback_pending;
      if (wait_credits)
        std::cout << "," << observed_credits;
      if (report_geometry)
        std::cout << "," << full.plan().tile_extent() << ","
                  << plan.tile_extent() << "," << elements;
      std::cout << std::endl;
    }
  }
}

// Some public operands carry the object ID of another input (for example a
// LUT quality report). Produce those inputs once and retain the actual owners
// for both the direct reference and the measured Run.
ps::ExecutionBindings setup_inputs(
    const std::filesystem::path& spec_path, ps::WorkflowDocument* target,
    const std::shared_ptr<ps::OperationRegistry>& registry,
    ps::ExecutionContext* context, const ps::PlanningOptions& planning,
    const ps::ResourceSet& resources, ps::tools::Files* files) {
  const ps::tools::JsonDocument spec(files->read(spec_path));
  const auto root = spec.root();
  const auto dir = spec_path.parent_path();
  auto source =
      ps::tools::psc::read_dag(files->read(dir / root.at("dag").text()));
  ps::GraphContext graph(source);
  auto compiled =
      take(ps::Compiler(registry).compile(graph, planning, resources));
  auto prepared = take(context->prepare(*compiled.plan));
  auto inputs = ps::tools::psx::read_bindings(
      (dir / root.at("bindings").text()).string(), *compiled.plan, files,
      take(context->resource_budget()), true);
  ps::ExecutionOptions options;
  options.maximum_work = UINT64_MAX;
  auto result =
      take(take(context->submit(prepared, inputs, {}, options)).join());
  ps::ExecutionBindings bindings;
  for (auto& input : target->inputs) {
    auto mapping = root.at("inputs").at(input.name);
    ps::ResultRef owner;
    if (auto original = mapping.optional("bound")) {
      auto name = original.text();
      auto found =
          std::find_if(inputs.inputs.begin(), inputs.inputs.end(),
                       [&](const auto& item) { return item.name == name; });
      if (found == inputs.inputs.end())
        throw std::runtime_error("unknown setup input");
      owner = found->result;
    } else {
      auto name = mapping.at("returned").text();
      owner = result.results.at(ps::ResourceString(name.begin(), name.end()));
    }
    input.result_schema =
        std::make_shared<const ps::SchemaTemplate>(owner.schema());
    bindings.inputs.push_back({input.name, std::move(owner)});
  }
  return bindings;
}
}  // namespace

int main(int argc, char** argv) try {
  auto registry = ps::make_default_operation_registry();
  if (argc == 2 && std::string(argv[1]) == "--inventory") {
    for (const auto& key : registry->keys()) {
      const auto traits = take(registry->find_traits(key));
      std::cout << key << "\t" << traits.input_count << "\t";
      for (const auto& out : traits.outputs)
        std::cout << out.key << ",";
      std::cout << "\t";
      for (const auto& param : traits.parameter_schema)
        std::cout << param.key << ":" << static_cast<unsigned>(param.type)
                  << ":" << param.required << ",";
      std::cout << "\n";
    }
    return 0;
  }
  const bool bound_mode = argc == 8 && std::string(argv[7]) == "--bound";
  const bool reprepare_stages =
      argc == 8 && std::string_view(argv[7]) == "--reprepare-stages";
  const bool reprepare =
      reprepare_stages ||
      (argc == 8 && std::string_view(argv[7]) == "--reprepare");
  const bool cold_stages =
      reprepare_stages ||
      (argc == 8 && std::string_view(argv[7]) == "--cold-stages");
  const bool cold_mode = reprepare || cold_stages ||
                         (argc == 8 && std::string_view(argv[7]) == "--cold");
  const bool roi_arguments = argc == 8 || argc == 9;
  const bool saturated =
      roi_arguments && std::string_view(argv[7]) == "--roi-saturated";
  const bool roi_mode =
      saturated ||
      (roi_arguments && std::string_view(argv[7]) == "--roi-contention");
  const bool stage_mode =
      cold_stages || (argc == 8 && std::string_view(argv[7]) == "--stages");
  const bool prepare_memory =
      argc == 8 && std::string_view(argv[7]) == "--prepare-memory";
  const bool work_requests =
      argc == 8 && std::string_view(argv[7]) == "--work-requests";
  if (argc != 7 && !bound_mode && !cold_mode && !roi_mode && !stage_mode &&
      !prepare_memory && !work_requests)
    throw std::runtime_error(
        "usage: executor_benchmark DAG BINDINGS MODULE TILE WORKERS "
        "SAMPLES "
        "[--bound|--cold|--roi-contention|--roi-saturated|--stages|--cold-"
        "stages|--reprepare|--reprepare-stages|--prepare-memory|--work-"
        "requests] (ROI modes accept an "
        "optional foreground tile extent)");
  ps::tools::Files files;
  stage = "read workflow";
  auto doc = ps::tools::psc::read_dag(files.read(argv[1]));
  unsigned workers = std::stoul(argv[5]), samples = std::stoul(argv[6]);
  if (!workers || !samples)
    throw std::runtime_error("empty measurement");
  ps::PlanningOptions planning;
  planning.tile_extent = std::stoull(argv[4]);
  stage = "compile";
  const auto manifest =
      std::filesystem::path(argv[1]).parent_path() / "resources.json";
  const bool metal =
      doc.nodes.size() == 1 &&
      doc.nodes.front().operation == "noise.perlin2002_3d_v1_strict_gpu";
  if (metal && cold_stages)
    throw std::runtime_error("cold stage trace requires a CPU workflow");
  if (metal && work_requests)
    throw std::runtime_error("ABI 9 work counts require a CPU workflow");
  if (metal)
    planning.execution_mode = ps::ExecutionMode::NativeGpu;
  ps::ResourceBudget resource_root;
  auto resources = ps::tools::read_resources(
      std::filesystem::exists(manifest) ? manifest.string() : "", &files,
      resource_root);
  ps::ExecutionContextConfig config;
  config.cpu_workers = workers;
  if (const auto* gpu = std::getenv("PHOTOSPIDER_BENCH_GPU_CREDITS")) {
    const auto n = std::stoull(gpu);
    if (!n || n > 4096)
      throw std::runtime_error("invalid GPU submission credit");
    config.maximum_gpu_submissions = static_cast<unsigned>(n);
  }
  if (const auto* queue = std::getenv("PHOTOSPIDER_BENCH_QUEUE_CAPACITY")) {
    const auto capacity = std::stoull(queue);
    if (!capacity || capacity > UINT32_MAX)
      throw std::runtime_error("invalid CPU queue capacity");
    config.maximum_queued_tasks = static_cast<unsigned>(capacity);
  }
  config.maximum_live_bytes = 2ULL << 30;
  ps::ResourceLimits limits;
  limits.capacity[ps::ResourceKind::Host] = 4ULL << 30;
  limits.capacity[ps::ResourceKind::Metadata] = 512ULL << 20;
  limits.capacity[ps::ResourceKind::Entries] = 16ULL << 20;
  config.managed_resources = limits;
  ps::ExecutorRegistry providers;
  check(providers.load_plugin(argv[3]));
  providers.freeze();
  const char* provider = std::getenv("PHOTOSPIDER_BENCH_PROVIDER");
  if (!provider)
    provider = "physical";
  if (bound_mode && std::string_view(provider) != "physical")
    throw std::runtime_error("bound host calls require the physical provider");
  ps::ExecutionContext ctx(registry, config, providers, provider);
  const auto setup = manifest.parent_path() / "setup.json";
  const bool has_setup = std::filesystem::exists(setup);
  ps::ExecutionBindings bindings;
  if (has_setup) {
    stage = "prepare fixture inputs";
    bindings =
        setup_inputs(setup, &doc, registry, &ctx, planning, resources, &files);
  }
  ps::ResourceSet setup_resources;
  if (roi_mode && argc == 9 && has_setup)
    setup_resources = resources;
  ps::GraphContext graph(doc);
  stage = "compile";
  auto compiled = take(
      ps::Compiler(registry).compile(graph, planning, std::move(resources)));
  const auto& plan = *compiled.plan;
  std::optional<ps::ExecutionPlan> independent_plan;
  if (cold_mode && !reprepare && !plan.input_declarations().empty()) {
    // Alternate distinct immutable publications of the same physical program.
    // Neither public call can inherit the preceding Plan's binding receipt.
    independent_plan = take(
        ps::Compiler(registry).plan(*compiled.ir_versions.back().ir, planning));
    if (independent_plan->digest().value != plan.digest().value ||
        &independent_plan->program() == &plan.program())
      throw std::runtime_error(
          "cold measurement needs independent equivalent Plans");
  }
  bool use_second_plan = false;
  const auto next_plan = [&]() -> const ps::ExecutionPlan& {
    if (independent_plan) {
      use_second_plan = !use_second_plan;
      if (use_second_plan)
        return *independent_plan;
    }
    return plan;
  };
  stage = "prepare";
  if (prepare_memory) {
    auto root = take(ctx.resource_budget());
    std::cout
        << "sample,phase,tasks,host_reserved,metadata_reserved,"
           "entries,allocated_metadata,peak_allocated_metadata,issued_work\n";
    for (unsigned i = 0; i < samples; ++i) {
      const auto record = [&](const char* phase) {
        const auto s = root.statistics();
        std::cout << i << "," << phase << "," << plan.program().tasks.size()
                  << "," << s.live[ps::ResourceKind::Host] << ","
                  << s.live[ps::ResourceKind::Metadata] << ","
                  << s.live[ps::ResourceKind::Entries] << ","
                  << s.allocated_metadata_bytes << ","
                  << s.peak_allocated_metadata_bytes << "," << s.issued.work
                  << "\n";
      };
      record("before");
      {
        auto owner = take(ctx.prepare(plan));
        record("prepared");
      }
      record("released");
    }
    return 0;
  }
  ps::PreparedPlan prepared;
  if (!cold_mode && !bound_mode)
    prepared = take(ctx.prepare(plan));
  stage = "bind fixtures";
  if (!has_setup)
    bindings = ps::tools::psx::read_bindings(
        std::string(argv[2]) == "-" ? "" : argv[2], plan, &files,
        take(ctx.resource_budget()), true);
  const char* binding_sets = std::getenv("PHOTOSPIDER_BENCH_BINDING_SETS");
  if (binding_sets && std::string_view(binding_sets) != "1" &&
      std::string_view(binding_sets) != "2")
    throw std::runtime_error("binding sets must be 1 or 2");
  const bool rotating = binding_sets && std::string_view(binding_sets) == "2";
  if (rotating &&
      (bound_mode || roi_mode || metal || has_setup || bindings.inputs.empty()))
    throw std::runtime_error(
        "rotating bindings require an ordinary CPU input fixture");
  if (saturated && !metal)
    throw std::runtime_error("saturated ROI probe requires a GPU workflow");
  if (roi_mode) {
    auto foreground = plan;
    auto fg_options = planning;
    std::unique_ptr<ps::GraphContext> fg_graph;
    ps::ExecutionBindings separate_bindings;
    const auto* fg_bindings = &bindings;
    if (argc == 9)
      fg_options.tile_extent =
          ps::tools::unsigned_number(argv[8], "foreground tile extent");
    if (fg_options.tile_extent != planning.tile_extent) {
      stage = "compile and bind foreground fixture";
      // Bind the identical input data in the layout of each plan. Both Runs
      // still share a Context, backend credits, workers and the resource root.
      if (has_setup)
        separate_bindings = setup_inputs(setup, &doc, registry, &ctx,
                                         fg_options, setup_resources, &files);
      fg_graph = std::make_unique<ps::GraphContext>(doc);
      foreground = *take(ps::Compiler(registry).compile(*fg_graph, fg_options,
                                                        plan.resources()))
                        .plan;
      if (!has_setup)
        separate_bindings = ps::tools::psx::read_bindings(
            std::string(argv[2]) == "-" ? "" : argv[2], foreground, &files,
            take(ctx.resource_budget()), true);
      fg_bindings = &separate_bindings;
    }
    if (!metal) {
      stage = "CPU foreground ROI";
      measure_roi_contention(ctx, prepared, bindings, foreground, *fg_bindings,
                             workers, samples, nullptr, 0, argc == 9);
      return 0;
    }
#if defined(PHOTOSPIDER_BENCH_METAL)
    stage = "Metal foreground ROI";
    doc.nodes.front().operation = "noise.perlin2002_3d_v1_strict_cpu_tiled";
    fg_options.execution_mode = ps::ExecutionMode::CpuExact;
    ps::GraphContext cpu_graph(doc);
    const auto oracle = take(ps::Compiler(registry).compile(
        cpu_graph, fg_options, plan.resources()));
    measure_roi_contention(
        ctx, prepared, bindings, foreground, *fg_bindings, workers, samples,
        &*oracle.plan,
        saturated ? std::min(workers, config.maximum_gpu_submissions) : 0,
        argc == 9);
    return 0;
#endif
  }
  if (metal) {
#if defined(PHOTOSPIDER_BENCH_METAL)
    if (bound_mode)
      throw std::runtime_error("Metal protocol requires an asynchronous Run");
    stage = "prepare strict CPU reference";
    doc.nodes.front().operation = "noise.perlin2002_3d_v1_strict_cpu_tiled";
    planning.execution_mode = ps::ExecutionMode::CpuExact;
    ps::GraphContext cpu_graph(doc);
    auto cpu_compiled =
        take(ps::Compiler(registry).compile(cpu_graph, planning));
    DirectCpu reference(*cpu_compiled.plan, bindings, workers);
    reference.measure();
    stage = "prepare independent Metal dispatch";
    ps::benchmark_internal::DirectMetalPerlin native(
        plan, bindings, std::min(workers, config.maximum_gpu_submissions));
    stage = "paired Metal submit and trace";
    for (int r = -1; r < static_cast<int>(samples); ++r) {
      ps::benchmark_internal::MetalMeasurement run, traced, isolated;
      for (unsigned pass = 0; pass < 3; ++pass) {
        switch ((static_cast<unsigned>(r + 1) + pass) % 3) {
          case 0:
            isolated = native.measure();
            break;
          case 1:
            run = ps::benchmark_internal::measure_metal(
                &ctx, next_plan(), prepared, bindings, workers, false);
            break;
          default:
            traced = ps::benchmark_internal::measure_metal(
                &ctx, next_plan(), prepared, bindings, workers, true);
            break;
        }
      }
      if (isolated.dispatches != traced.dispatches)
        throw std::runtime_error("Metal dispatch count mismatch");
      if (r == -1 || r + 1 == static_cast<int>(samples)) {
        reference.verify(traced.result);
        reference.verify(run.result);
        native.verify(run.result);
      }
      if (r >= 0)
        std::cout << r << "," << isolated.gpu_active << "," << run.callback
                  << "," << run.wall << "," << traced.wall << ","
                  << traced.gpu_sum << "," << traced.dispatches << ","
                  << traced.copy_bytes << "," << traced.cpu_copy_ns << ","
                  << traced.cpu_kernel_ns << "," << traced.gpu_active << ","
                  << isolated.gpu_sum << "," << isolated.wall << ","
                  << isolated.gpu_span << "," << traced.peak_inflight << ","
                  << isolated.overlapping_commands << ","
                  << traced.overlapping_commands << std::endl;
    }
    return 0;
#else
    throw std::runtime_error(
        "direct Perlin requires Metal support in this benchmark build");
#endif
  }
  stage = "direct preparation";
  WorkRequests requests;
  DirectCpu direct(plan, bindings, workers,
                   work_requests ? &requests : nullptr);
  if (work_requests) {
    ps::ExecutionOptions options;
    options.maximum_parallelism = workers;
    options.maximum_work = UINT64_MAX;
    std::cout << "sample,tasks,requests,zero_requests,direct_work,direct_"
                 "stages,run_work,run_stages\n";
    for (unsigned i = 0; i < samples; ++i) {
      direct.measure();
      auto result =
          take(take(ctx.submit(prepared, bindings, {}, options)).join());
      direct.verify(result);
      const auto& issued = result.diagnostics.issued_work;
      std::cout << i << "," << plan.program().tasks.size() << ","
                << requests.calls.exchange(0) << ","
                << requests.zero.exchange(0) << "," << requests.work.exchange(0)
                << "," << requests.stages.exchange(0) << "," << issued.work
                << "," << issued.stages << "\n";
    }
    return 0;
  }
  if (bound_mode) {
    stage = "prebind Host call";
    const auto budget = take(ctx.resource_budget());
    const auto start = time_ns();
    auto session =
        take(ps::benchmark::BoundHostCall::prepare(plan, bindings, budget));
    const auto setup_ns = time_ns() - start;
    auto observe = [](void* context, const ps_kernel_const_view_v8*,
                      std::size_t) {
      *static_cast<std::uint64_t*>(context) = time_ns();
    };
    auto verify = [](void* context, const ps_kernel_const_view_v8* results,
                     std::size_t count) {
      static_cast<DirectCpu*>(context)->verify_borrowed(results, count);
    };
    stage = "bound Host call";
    for (unsigned r = 0; r < samples; ++r) {
      DirectCpu::Measurement entry;
      if (r % 2)
        entry = direct.measure();
      std::uint64_t observed = 0;
      const auto begin = time_ns();
      check(session->execute(observe, &observed));
      const auto wall = time_ns() - begin;
      if (!(r % 2))
        entry = direct.measure();
      if (r == 0 || r + 1 == samples)
        check(session->execute(verify, &direct));
      std::cout << r << "," << entry.compute_ns << "," << observed - begin
                << "," << wall << "," << setup_ns << std::endl;
    }
    // Exercise observer lifetime and invalidation after numerical timing.
    struct Invalidation {
      std::shared_ptr<ps::benchmark::BoundHostCall>* owner;
      ps::GraphContext* graph;
      ps::WorkflowDocument* document;
      bool rejected = false;
    } invalidation{&session, &graph, &doc};
    auto invalidate = [](void* raw, const ps_kernel_const_view_v8*,
                         std::size_t) {
      auto& test = *static_cast<Invalidation*>(raw);
      test.rejected = (*test.owner)->execute(nullptr, nullptr).code ==
                      ps::ErrorCode::InvalidArgument;
      test.owner->reset();
      test.graph->replace(*test.document);
    };
    const auto terminal = session->execute(invalidate, &invalidation);
    if (!invalidation.rejected || terminal.code != ps::ErrorCode::Stale)
      throw std::runtime_error(
          "incorrect bound observer reentry or stale status");
    return 0;
  }
  ps::ExecutionBindings alternate;
  std::unique_ptr<DirectCpu> alternate_reference;
  if (rotating) {
    alternate = ps::tools::psx::read_bindings(
        argv[2], plan, &files, take(ctx.resource_budget()), true);
    alternate_reference = std::make_unique<DirectCpu>(plan, alternate, workers);
  }
  stage = "execution";
  for (int r = -3; r < static_cast<int>(samples); ++r) {
    const bool use_alternate = rotating && r % 2 != 0;
    auto& reference = use_alternate ? *alternate_reference : direct;
    const auto& active_bindings = use_alternate ? alternate : bindings;
    DirectCpu::Measurement entry;
    std::uint64_t callback = 0;
    ps::ExecutionOptions options;
    options.maximum_parallelism = workers;
    options.maximum_work = UINT64_MAX;
    options.trace_capacity =
        stage_mode ? std::max(plan.program().tasks.size(), plan.calls().size())
                   : 0;
    std::uint64_t begin = 0;
    options.on_call_retired = [&](const ps::CallRecord& rec) {
      if (rec.outcome == ps::CallOutcome::Failed)
        throw std::runtime_error("unsuccessful retirement");
      callback = time_ns() - begin;
    };
    if (r % 2)
      entry = reference.measure();
    begin = time_ns();
    ps::PreparedPlan fresh;
    if (cold_mode)
      fresh = take(ctx.prepare(next_plan()));
    const auto prepare_time = cold_stages ? time_ns() - begin : 0;
    auto handle = take(
        ctx.submit(cold_mode ? fresh : prepared, active_bindings, {}, options));
    const auto submit_time = stage_mode ? time_ns() - begin : 0;
    auto joined = handle.join();
    if (!joined.ok()) {
      const auto diagnostics = handle.observation().snapshot();
      const auto& rejected = diagnostics.last_block_admission_failure;
      std::cerr << "join error=" << static_cast<unsigned>(joined.status().code)
                << " reason=" << static_cast<unsigned>(joined.status().reason)
                << " task="
                << joined.status().detail.task_id.value_or(ps::physical::none)
                << " tasks=" << diagnostics.completed_tasks;
      if (rejected && rejected->capacity.exhausted) {
        auto kind = *rejected->capacity.exhausted;
        std::cerr << " resource=" << static_cast<unsigned>(kind)
                  << " requested=" << rejected->capacity.requested[kind]
                  << " available=" << rejected->capacity.available[kind];
      }
      std::cerr << "\n";
    }
    auto result = take(std::move(joined));
    auto wall = time_ns() - begin;
    if (!callback)
      throw std::runtime_error("missing callback");
    if (!(r % 2))
      entry = reference.measure();
    if (r == -1 || r == static_cast<int>(samples) - 1)
      reference.verify(result);
    if (stage_mode && r >= 0) {
      const auto& d = result.diagnostics;
      std::vector<ps::ExecutionTaskTiming> tasks(d.task_timing_count);
      std::vector<ps::ExecutionCallTiming> calls(d.call_timing_count);
      if (tasks.empty() || calls.empty() || d.dropped_task_timings ||
          d.dropped_call_timings ||
          handle.observation().copy_task_timings(tasks.data(), tasks.size()) !=
              tasks.size() ||
          handle.observation().copy_call_timings(calls.data(), calls.size()) !=
              calls.size())
        throw std::runtime_error("incomplete stage trace");
      const auto epoch = d.host_epoch_ns - begin;
      std::uint64_t ready = UINT64_MAX, start = UINT64_MAX, finished = 0,
                    consumed = 0;
      for (const auto& t : tasks) {
        ready = std::min(ready, t.ready_ns);
        start = std::min(start, t.cpu_start_ns);
        finished = std::max(finished, t.completion_ns);
        consumed = std::max(consumed, t.consumed_ns);
      }
      if (r == 0) {
        std::cout
            << "sample,pure_ns,submit_return_ns,run_epoch_ns,first_ready_ns,"
               "first_cpu_start_ns,"
               "last_completion_ns,last_consumed_ns,last_retirement_ns,"
               "callback_ns,join_ns,observer_queue_ns,coordinator_waits";
        if (cold_stages)
          std::cout << ",prepare_ns";
        std::cout << '\n';
      }
      std::cout << r << "," << entry.compute_ns << "," << submit_time << ","
                << epoch << "," << epoch + ready << "," << epoch + start << ","
                << epoch + finished << "," << epoch + consumed << ","
                << epoch + calls.back().retired_ns << "," << callback << ","
                << wall << "," << d.observer_queue_wait_ns << ","
                << d.coordinator_waits;
      if (cold_stages)
        std::cout << "," << prepare_time;
      std::cout << std::endl;
      continue;
    }
    if (r >= 0) {
      std::cout << r << "," << entry.compute_ns << "," << callback << ","
                << wall << "," << entry.start_spread_ns << ","
                << entry.elapsed_ns << "," << reference.levels();
      if (plan.calls().size() > 1) {
        for (Id i = 0; i < plan.calls().size(); ++i)
          std::cout << "," << reference.measure(i).compute_ns;
      }
      std::cout << std::endl;
    }
  }
  return 0;
} catch (const std::exception& e) {
  std::cerr << stage << ": " << e.what() << "\n";
  return 1;
}
