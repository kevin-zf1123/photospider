#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "cache_build_identity.hpp"  // NOLINT(build/include_subdir)
#include "photospider/core/callback_environment.hpp"
#include "photospider/core/cancellation_poll.hpp"
#include "photospider/core/checked_math.hpp"
#include "photospider/core/resource_observation.hpp"
#include "photospider/data/result_device_access.hpp"
#include "photospider/data/result_identity.hpp"
#include "photospider/plugin/fixed_invocation.hpp"
#include "photospider/plugin/work_credit_service.hpp"
#include "plugins/executors/physical/block_memory.hpp"
#include "plugins/executors/physical/cpu_copy.hpp"
#include "plugins/executors/physical/cpu_workers.hpp"
#include "plugins/executors/physical/diagnostics.hpp"
#include "plugins/executors/physical/fair_admission.hpp"
#include "plugins/executors/physical/native_gpu.hpp"
#include "plugins/executors/physical/physical_context.hpp"
#include "plugins/executors/physical/task_schedule.hpp"
#include "plugins/executors/physical/tile_cache.hpp"
#include "plugins/executors/physical/tile_view.hpp"
#include "sdk/execution/checked_host_bindings.hpp"
#include "sdk/execution/provider.hpp"
#include "sdk/execution/thread_retirement.hpp"
#include "sdk/operation/kernel_preparation_workspace.hpp"
#include "src/lib/core/work_credits.hpp"
#include "src/lib/data/prepared_result_member.hpp"
#include "src/lib/data/result_window_access.hpp"

namespace ps::execution_internal {
namespace {
using Id = physical::Id;
Status failure(ErrorCode code, const char* text) {
  return {code, text};
}
unsigned priority(const Status& status) {
  return status.ok()                           ? 0
         : status.code == ErrorCode::Cancelled ? 3
         : status.code == ErrorCode::Stale     ? 2
                                               : 1;
}
// A whole-image kernel or an isolated ROI can issue many work checkpoints
// even though only one CPU lane is useful.
bool single_lane_work_kernel(const ExecutionPlan& plan) {
  const auto& program = plan.program();
  if (program.tasks.size() != 1)
    return false;
  const auto& task = program.tasks.front();
  if (task.kind != physical::TaskKind::Kernel ||
      program.kernels.at(task.kernel).abi_version != 9)
    return false;
  std::uint64_t remaining = 8 * 1024;
  const auto reaches_threshold = [&](Id id) {
    const auto bytes = program.tiles[id].bytes;
    if (bytes >= remaining)
      return true;
    remaining -= bytes;
    return false;
  };
  for (const auto& read : task.reads)
    if (reaches_threshold(read.tile))
      return true;
  if (std::any_of(task.writes.begin(), task.writes.end(), reaches_threshold))
    return true;
  if (plan.output_requests().size() != 1)
    return false;
  const auto& output = *plan.output_requests().begin();
  if (output.second.members.size() != 1)
    return false;
  const auto& member = *output.second.members.begin();
  return member.second.size() == 1 &&
         plan.output(output.first).tile_grids.at(member.first).tile_count() > 1;
}
bool small_host_copy(const physical::Program& program, Id task) {
  const auto& desc = program.tasks[task];
  if (desc.kind != physical::TaskKind::Copy ||
      program.tiles[desc.reads.front().tile].domain != physical::Domain::Host)
    return false;
  const auto bytes = full_host_copy(program, desc);
  return bytes && bytes <= 65536;
}
bool serial_host_block(const physical::Program& program) {
  if (program.blocks.size() != 1 ||
      program.blocks.front().end != physical::EndKind::Return)
    return false;
  const auto& tasks = program.blocks.front().tasks;
  for (std::size_t i = 0; i < tasks.size(); ++i) {
    const auto& task = program.tasks[tasks[i]];
    const auto& placement = program.placements[task.placement];
    if (placement.backend != physical::Backend::Cpu ||
        placement.domain != physical::Domain::Host ||
        (i && std::find(task.predecessors.begin(), task.predecessors.end(),
                        tasks[i - 1]) == task.predecessors.end()))
      return false;
  }
  return !tasks.empty();
}
enum class InlineCpu { Off, Copy, Bounded, Serial };
bool can_inline(const ExecutionPlan& plan, Id id, InlineCpu mode) {
  const auto& program = plan.program();
  const auto& task = program.tasks[id];
  if (small_host_copy(program, id))
    return true;
  if (task.kind != physical::TaskKind::Kernel || task.call == physical::none ||
      mode == InlineCpu::Copy)
    return false;
  const auto& op = *plan.calls()[task.call].prepared;
  if (mode == InlineCpu::Serial && program.tasks.size() > 1 &&
      program.kernels[task.kernel].abi_version == 9 &&
      op.traits().side_effect_free)
    return true;
  return program.kernels[task.kernel].abi_version == 8 &&
         plugin_internal::KernelPreparationWorkspace::bounded_cpu(op);
}
void copy_status(Status* target, const Status& source) {
  target->code = source.code;
  target->reason = source.reason;
  target->detail = source.detail;
  target->message.assign(source.message.data(),
                         std::min<std::size_t>(source.message.size(),
                                               PS_KERNEL_MESSAGE_CAPACITY_V8));
}
// Retirement moves this owner with the public record. Observer copies are
// caller-owned; the delivery lane retains this original through callback exit.
struct DeliveryRecord {
  DeliveryRecord() = default;
  explicit DeliveryRecord(const ResourceLease& metadata)
      : allocation(metadata) {
    record.status.message.reserve(PS_KERNEL_MESSAGE_CAPACITY_V8);
    allocation.commit(record.status.message.capacity() + 1);
  }
  DeliveryRecord(DeliveryRecord&&) noexcept = default;
  DeliveryRecord& operator=(DeliveryRecord&& other) noexcept {
    if (this != &other) {
      DeliveryRecord replaced(std::move(other));
      allocation.swap(replaced.allocation);
      std::swap(record, replaced.record);
      std::swap(queued_ns, replaced.queued_ns);
    }
    return *this;
  }
  core_internal::MetadataAllocation allocation;
  CallRecord record;
  std::uint64_t queued_ns = 0;
};
static_assert(std::is_nothrow_move_constructible_v<CallRecord> &&
              std::is_nothrow_move_assignable_v<CallRecord>);
static_assert(sizeof(std::string) < PS_KERNEL_MESSAGE_CAPACITY_V8);
struct TileOwner {
  std::shared_ptr<const CpuStorage> storage;
  std::shared_ptr<const gpu_internal::DeviceStorage> device;
  std::uint64_t offset = 0;
  const std::uint8_t* host_data = nullptr;
  TileOwner() = default;
  TileOwner(std::shared_ptr<const CpuStorage> value, std::uint64_t base)
      : storage(std::move(value)), offset(base) {
    if (storage) {
      const auto* start = storage->bytes().data();
      host_data = start ? start + base : nullptr;
    }
  }
  TileOwner(std::shared_ptr<const gpu_internal::DeviceStorage> value,
            std::uint64_t base)
      : device(std::move(value)), offset(base) {}
  const void* allocation() const {
    return device ? device->handle() : host_data;
  }
};
struct ValueIdentity {
  ResourceLease metadata;
  // Kernel association; Imported values retain the external source ID.
  // Their canonical COPY envelope instead consumes its own reservation.
  std::uint64_t object = 0;
  Id original = physical::none;
  bool canonical_allowed = true;
  data_internal::ResultIdentity reservation;
  WeakResultRef canonical;
};
struct Incoming {
  Incoming() = default;
  Incoming(const ResourceLease& lease, std::size_t tiles_count,
           std::size_t values_count)
      : tile_allocation(lease),
        identity_allocation(lease),
        canonical_allocation(lease) {
    tiles.resize(tiles_count);
    tile_allocation.commit(tiles.capacity() * sizeof(tiles[0]));
    identities.resize(values_count);
    identity_allocation.commit(identities.capacity() * sizeof(identities[0]));
    canonical.resize(values_count);
    canonical_allocation.commit(canonical.capacity() * sizeof(canonical[0]));
  }
  Incoming(Incoming&&) noexcept = default;
  Incoming& operator=(Incoming&& other) noexcept {
    if (this != &other) {
      Incoming replaced(std::move(other));
      tile_allocation.swap(replaced.tile_allocation);
      identity_allocation.swap(replaced.identity_allocation);
      canonical_allocation.swap(replaced.canonical_allocation);
      tiles.swap(replaced.tiles);
      identities.swap(replaced.identities);
      canonical.swap(replaced.canonical);
    }
    return *this;
  }
  core_internal::MetadataAllocation tile_allocation, identity_allocation,
      canonical_allocation;
  std::vector<TileOwner> tiles;
  std::vector<std::shared_ptr<ValueIdentity>> identities;
  // Strong canonical owners survive only the boundary/admission handoff.
  std::vector<ResultRef> canonical;
};
struct FrameIdentities {
  ResourceLease metadata;
  std::unique_ptr<ValueIdentity[]> values;
};
std::shared_ptr<FrameIdentities> allocate_frame_identities(
    const ResourceBudget& budget, std::size_t count) {
  if (count < 256)
    return {};
  std::uint64_t bytes;
  if (!core_internal::checked_multiply_add(count, sizeof(ValueIdentity),
                                           sizeof(FrameIdentities), &bytes))
    throw std::bad_alloc();
  auto lease = budget.reserve(ResourceCapacity::host(bytes, bytes));
  if (!lease.ok())
    throw lease.status();
  auto batch = std::make_shared<FrameIdentities>();
  batch->metadata = lease.take_value();
  core_internal::ResourceMetadataAccess::commit(batch->metadata,
                                                sizeof(FrameIdentities));
  batch->values = std::make_unique<ValueIdentity[]>(count);
  core_internal::ResourceMetadataAccess::commit(batch->metadata,
                                                count * sizeof(ValueIdentity));
  return batch;
}
Result<std::shared_ptr<ValueIdentity>> make_identity(
    const ResourceBudget& budget, Id original,
    const ResultRef* external = nullptr,
    std::shared_ptr<ValueIdentity> state = {}) {
  using Answer = Result<std::shared_ptr<ValueIdentity>>;
  if (!state) {
    auto lease = budget.reserve(ResourceCapacity::host(
        sizeof(ValueIdentity) + 64, sizeof(ValueIdentity) + 64));
    if (!lease.ok())
      return Answer(lease.status());
    state = std::make_shared<ValueIdentity>();
    state->metadata = lease.take_value();
    core_internal::ResourceMetadataAccess::commit(state->metadata,
                                                  sizeof(ValueIdentity));
  }
  state->original = original;
  if (external) {
    state->object = external->object_id();
    state->canonical = external->weak();
  } else {
    auto reserved = data_internal::ResultIdentity::reserve();
    if (!reserved.ok())
      return Answer(reserved.status());
    state->reservation = reserved.take_value();
    state->object = state->reservation.id();
  }
  return Answer(std::move(state));
}
bool complete_identity(const physical::Program& program,
                       const ValueIdentity& identity, Id value,
                       const TileRequest* selection = nullptr) {
  if (!identity.canonical_allowed)
    return false;
  const auto& original = program.values[identity.original];
  const auto& current = program.values[value];
  if (original.tiles.size() != current.tiles.size())
    return false;
  for (std::size_t i = 0; i < original.tiles.size(); ++i) {
    const auto& a = program.tiles[original.tiles[i]];
    const auto& b = program.tiles[current.tiles[i]];
    if (a.member != b.member || a.tile_index != b.tile_index)
      return false;
    if (selection) {
      auto member = selection->members.find(b.member);
      if (member == selection->members.end() ||
          !member->second.contains(b.tile_index))
        return false;
    }
  }
  return true;
}
}  // namespace
// Reuse idle coordinators without queuing one Run behind another. The thread
// retains its independent slot, including when provider destruction releases
// the public Context on that thread. Final Run/provider releases hold no lock.
struct CoordinatorSlot final {
  static Result<std::shared_ptr<CoordinatorSlot>> create(
      const ResourceBudget& budget) {
    constexpr auto bytes = sizeof(CoordinatorSlot) + 64;
    auto lease = budget.reserve(ResourceCapacity::host(bytes, bytes));
    if (!lease.ok())
      return Result<std::shared_ptr<CoordinatorSlot>>(lease.status());
    auto slot = std::make_shared<CoordinatorSlot>();
    slot->metadata = lease.take_value();
    slot->retirement =
        executor_sdk::reserve_thread_retirement(budget.code_owner());
    core_internal::ResourceMetadataAccess::commit(slot->metadata,
                                                  sizeof(CoordinatorSlot));
    return Result<std::shared_ptr<CoordinatorSlot>>(std::move(slot));
  }
  ~CoordinatorSlot() noexcept {
    stop();
    join();
  }
  bool submit(const std::shared_ptr<CoordinatorSlot>& self,
              const std::shared_ptr<RunState>& run, bool once = false) {
    std::unique_lock<std::mutex> lock(mutex);
    if (busy || stopping)
      return false;
    // No job has been accepted if thread creation fails. Context admission
    // serializes thread creation with shutdown and joining.
    if (!worker.joinable())
      worker = std::thread([self, once] { self->serve(once); });
    busy = true;
    job = run;
    changed.notify_one();
    return true;
  }
  void stop() noexcept {
    std::lock_guard<std::mutex> lock(mutex);
    stopping = true;
    changed.notify_one();
  }
  bool idle() noexcept {
    std::lock_guard<std::mutex> lock(mutex);
    return !busy;
  }
  // Only the Context's serialized owner joins. The slot destructor is the
  // final fallback after that owner has released it. Never hold a slot lock
  // while waiting: serve() must release its Run before it becomes idle.
  void join(bool wait = true) noexcept {
    if (!worker.joinable())
      return;
    if (!wait || worker.get_id() == std::this_thread::get_id())
      executor_sdk::retire_thread(std::move(worker), std::move(retirement));
    else
      worker.join();
  }
  static void join_all(std::shared_ptr<CoordinatorSlot> slots,
                       bool wait = true) noexcept {
    while (slots) {
      auto slot = std::move(slots);
      slots = std::move(slot->next);
      slot->join(wait);
    }
  }
  void serve(bool once) noexcept;
  std::unique_ptr<executor_sdk::ThreadRetirement> retirement;
  ResourceLease metadata;
  std::mutex mutex;
  std::condition_variable changed;
  std::shared_ptr<RunState> job;
  std::thread worker;
  std::shared_ptr<CoordinatorSlot> next;
  bool busy = false, stopping = false;
};
struct ContextState {
  static ResourceLease reserve(const ResourceBudget& budget,
                               std::uint32_t count,
                               const ExecutionContextConfig& config) {
    auto bytes =
        sizeof(ContextState) +
        CpuWorkers::metadata_bytes(count, config.maximum_queued_tasks) +
        std::uint64_t{config.maximum_runs} * sizeof(std::weak_ptr<RunState>);
    auto capacity = ResourceCapacity::host(bytes, bytes);
    // GPU submissions have no context FIFO; their completion slots are
    // reserved in the owning Run frame.
    capacity[ResourceKind::Queue] = config.maximum_queued_tasks;
    auto lease = budget.reserve(capacity);
    if (!lease.ok())
      throw std::invalid_argument("context resources exceed configured limits");
    auto admitted = lease.take_value();
    // The enclosing heap object exists before its constructor enters here.
    // Member-construction failure releases this lease after constructed
    // storage.
    core_internal::ResourceMetadataAccess::commit(admitted,
                                                  sizeof(ContextState));
    return admitted;
  }
  ContextState(std::shared_ptr<OperationRegistry> operations,
               std::uint32_t count, ExecutionContextConfig config,
               ResourceBudget limits)
      : registry(std::move(operations)),
        budget(std::move(limits)),
        result_growth(config.result_growth_limits()),
        metadata(reserve(budget, count, config)),
        workers(count, config.maximum_queued_tasks, metadata, cpu_admission,
                executing_runs),
        cpu_count(count),
        gpu_count(config.maximum_gpu_submissions),
        gpu_available(gpu_count),
        maximum_runs(config.maximum_runs),
        tile_cache(budget, config.tile_cache_bytes) {
    runs.reserve(maximum_runs);
    core_internal::ResourceMetadataAccess::commit(
        metadata, runs.capacity() * sizeof(runs[0]));
    // Preallocate a stable Context baseline, but start each thread only when
    // its first Run arrives. Constructor failure leaves no waiters.
    for (auto& slot : coordinators) {
      auto created = CoordinatorSlot::create(budget);
      if (!created.ok())
        throw std::invalid_argument("context coordinator resources exhausted");
      slot = created.take_value();
    }
  }
  ~ContextState() noexcept { shutdown_coordinators(); }
  std::shared_ptr<CoordinatorSlot> take_idle_coordinators() noexcept {
    // Called with mutex held. Keep handles tracked during coordinator reentry:
    // joining another coordinator's thread-local cleanup could form a cycle,
    // and detaching here would lose the next external shutdown's join boundary.
    std::shared_ptr<CoordinatorSlot> retired;
    if (executor_sdk::on_coordinator_thread())
      return retired;
    for (auto* link = &temporary_coordinators; *link;) {
      if (!(*link)->idle()) {
        link = &(*link)->next;
        continue;
      }
      auto slot = std::move(*link);
      *link = std::move(slot->next);
      slot->next = std::move(retired);
      retired = std::move(slot);
    }
    // Run/provider release has finished, but thread-local destructors can
    // still re-enter the Context. The caller joins only after unlocking.
    return retired;
  }
  void shutdown_coordinators() noexcept {
    // Closed admission gives this caller exclusive ownership of the handles.
    // Stop every waiter before joining. Coordinator-originated destruction
    // detaches all of them to avoid both self-join and cross-Context join
    // cycles.
    for (const auto& slot : coordinators)
      if (slot)
        slot->stop();
    for (auto slot = temporary_coordinators; slot; slot = slot->next)
      slot->stop();
    for (const auto& slot : coordinators)
      if (slot)
        slot->join(!executor_sdk::on_coordinator_thread());
    // Unlink iteratively, including the self slot, to avoid recursive teardown
    // and to release each completed coordinator's metadata before returning.
    CoordinatorSlot::join_all(std::move(temporary_coordinators),
                              !executor_sdk::on_coordinator_thread());
  }
  std::shared_ptr<OperationRegistry> registry;
  ResourceBudget budget;
  std::array<std::shared_ptr<CoordinatorSlot>, 2> coordinators;
  std::shared_ptr<CoordinatorSlot> temporary_coordinators;
  const ResultGrowthLimits result_growth;
  std::shared_ptr<gpu_internal::Device> device;
  ResourceLease metadata;
  executor_sdk::HostInputCache input_cache;
  FairAdmission cpu_admission, gpu_admission;
  // A scheduling hint. Ownership and worker limits stay with admission.
  std::atomic<std::uint32_t> executing_runs{0};
  CpuWorkers workers;
  void release_gpu(unsigned count = 1) noexcept {
    if (count && gpu_available.fetch_add(count) == 0)
      gpu_admission.notify_available();
  }
  std::uint32_t cpu_count, gpu_count;
  std::atomic<std::uint32_t> gpu_available;
  std::uint32_t maximum_runs;
  TileCache tile_cache;
  std::mutex mutex;
  bool closed = false;
  std::uint64_t next_run = 1;
  std::vector<std::weak_ptr<RunState>> runs;
};
struct BlockRequirements {
  std::uint64_t work;
  std::array<std::uint32_t, 2> lanes;
  std::optional<std::uint64_t> host_output_count;
};
// Each task stores its unique reader tiles followed by its invocation output
// ports in a single plan-owned table. The physical task gives the write count.
struct TaskBindingOffsets {
  std::size_t reads;
  std::size_t ports;
};
constexpr std::uint32_t maximum_cpu_group = 16;
constexpr std::uint32_t throughput_cpu_group = 64;
// The immutable task reads are also the unique reader holds when their IDs
// are strictly increasing within each task. Consecutive ranges can derive
// these IDs from the first task. Both forms have positional output ports.
struct HostBindingRange {
  const physical::TaskDesc* first = nullptr;
  bool linear_reads = false;
};
HostBindingRange host_binding_range(const ExecutionPlan& plan,
                                    std::size_t workers) {
  const auto& p = plan.program();
  if (p.tasks.size() < 2 || p.calls.size() != 1 || p.blocks.size() != 1 ||
      p.blocks.front().tasks != p.calls.front().tasks)
    return {};
  const auto& first = p.tasks.front();
  const auto& ports = plan.calls().front().outputs;
  if (first.writes.empty() || first.writes.size() > ports.size())
    return {};
  // Limit range preparation to plans large enough to amortize certification.
  const auto view_count = first.reads.size() + first.writes.size();
  if (p.layouts.size() / view_count <= workers * maximum_cpu_group)
    return {};
  bool linear_reads = true;
  for (std::size_t i = 0; i < p.tasks.size(); ++i) {
    const auto& t = p.tasks[i];
    if (p.blocks.front().tasks[i] != i || t.call != 0 ||
        t.kind != physical::TaskKind::Kernel || !t.predecessors.empty() ||
        t.reads.size() != first.reads.size() ||
        t.writes.size() != first.writes.size() ||
        p.placements[t.placement].backend != physical::Backend::Cpu ||
        p.placements[t.placement].domain != physical::Domain::Host)
      return {};
    for (std::size_t j = 0; j < t.reads.size(); ++j) {
      const auto tile = t.reads[j].tile;
      if (j && tile <= t.reads[j - 1].tile)
        return {};
      if (tile < i || tile - i != first.reads[j].tile)
        linear_reads = false;
    }
    for (std::size_t j = 0; j < t.writes.size(); ++j)
      if (p.tiles[t.writes[j]].value != ports[j])
        return {};
  }
  return {&first, linear_reads};
}
// One call with repeated or rotating ordered reads. Only the task interval
// and shift are plan-owned. Addresses and object identities belong to a Frame.
struct SharedReads {
  Id first = 0;
  std::size_t count = 0, width = 0;
  bool rotating = false;
  bool contains(Id task) const { return task >= first && task - first < count; }
  std::size_t shift(Id task) const {
    return rotating ? (task - first) % width : 0;
  }
};
SharedReads shared_host_reads(const physical::Program& p) {
  if (p.blocks.size() != 1)
    return {};
  const auto equal = [](const auto& a, const auto& b) {
    return a.tile == b.tile && a.port == b.port && a.layout == b.layout;
  };
  for (const auto& call : p.calls) {
    if (call.tasks.size() < 8)
      continue;
    const auto first = call.tasks.front();
    const auto& base = p.tasks[first].reads;
    if (base.size() < 8 ||
        std::any_of(base.begin(), base.end(), [&](const auto& r) {
          return p.tiles[r.tile].domain != physical::Domain::Host;
        }))
      continue;
    bool identical = true, rotating = true;
    for (std::size_t i = 0; i < call.tasks.size() && (identical || rotating);
         ++i) {
      const auto id = call.tasks[i];
      const auto& t = p.tasks[id];
      if (id != first + i || t.kind != physical::TaskKind::Kernel ||
          p.placements[t.placement].backend != physical::Backend::Cpu ||
          t.reads.size() != base.size()) {
        identical = rotating = false;
        break;
      }
      identical = identical && std::equal(t.reads.begin(), t.reads.end(),
                                          base.begin(), equal);
      const auto cut = base.begin() + i % base.size();
      const auto split = t.reads.begin() + (base.end() - cut);
      rotating = rotating && std::equal(t.reads.begin(), split, cut, equal) &&
                 std::equal(split, t.reads.end(), base.begin(), equal);
    }
    if (identical || rotating)
      return {first, call.tasks.size(), base.size(), !identical};
  }
  return {};
}

// Select a large contiguous directory of short-lived, equally sized tiles.
// Return values, native storage, stronger alignment and CFG bindings use
// independent shared owners. A Run with an observer also needs those owners.
PrivateHostRange private_host_range(const physical::Program& p) {
  if (p.blocks.size() != 1 ||
      p.blocks.front().end != physical::EndKind::Return ||
      p.blocks.front().return_values.size() != 1)
    return {};
  const auto returned = p.blocks.front().return_values.front();
  const auto alignment = host_page_alignment();
  PrivateHostRange best, current;
  for (Id id = 0; id < p.tiles.size(); ++id) {
    const auto& tile = p.tiles[id];
    if (tile.value == returned || tile.domain != physical::Domain::Host ||
        p.values[tile.value].kind != physical::ValueKind::Produced ||
        tile.producer == physical::none || tile.alignment > alignment ||
        tile.bytes > 4096) {
      current = {};
      continue;
    }
    if (!current.count || current.tile_bytes != tile.bytes)
      current = {id, 0, tile.bytes};
    ++current.count;
    if (current.count > best.count)
      best = current;
  }
  return best.count >= 256 ? best : PrivateHostRange{};
}
namespace {
thread_local const void* compiled_program = nullptr;
thread_local const CompiledPlanCode* compiled_code = nullptr;
}  // namespace
const char* compiled_runtime_identity() {
  return PHOTOSPIDER_CACHE_BUILD_ID;
}
bool set_compiled_plan(const void* program, const CompiledPlanCode* code) {
  const bool consumed = compiled_program == nullptr && compiled_code != nullptr;
  compiled_program = program;
  compiled_code = code;
  return consumed;
}
struct PreparedState {
  const CompiledPlanCode* code = nullptr;
  PrivateHostRange private_outputs;
  std::size_t produced_identities = 0;
  SharedReads shared_reads;
  ResourceLease metadata;
  std::shared_ptr<ContextState> context;
  ExecutionPlan plan;
  ResourceVector<ResourceVector<data_internal::PreparedResultMember>>
      publications;
  std::optional<NativeAllocations> native;
  std::vector<PreparedKernel> kernels;
  std::vector<ps_kernel_layout_v8> layouts;
  std::vector<TaskBindingOffsets> task_bindings;
  std::vector<Id> binding_ids;
  const physical::TaskDesc* range_first_task = nullptr;
  template <typename F>
  void for_each_reader(Id task, F visit) const {
    if (range_first_task) {
      const auto& reads = linear_reader_range
                              ? range_first_task->reads
                              : plan.program().tasks[task].reads;
      const auto offset = linear_reader_range ? task : 0;
      for (const auto& read : reads)
        visit(read.tile + offset);
      return;
    }
    const auto offsets = task_bindings[task];
    for (auto i = offsets.reads; i < offsets.ports; ++i)
      visit(binding_ids[i]);
  }
  std::vector<BlockRequirements> blocks;
  // Indexed, certified submissions bind the sealed tiles without Regions.
  // Other submissions share a directory in declaration and tile order.
  std::size_t input_tile_count = 0;
  mutable std::once_flag input_region_once;
  mutable core_internal::MetadataAllocation input_region_allocation;
  mutable std::vector<Region> input_regions;
  void ensure_input_regions() const {
    if (!input_tile_count)
      return;
    std::call_once(input_region_once, [this] {
      // Publish only after the directory is complete. An allocation failure
      // unwinds both the local storage and its charges before a later retry.
      core_internal::MetadataAllocation allocated(metadata);
      std::vector<Region> regions;
      regions.reserve(input_tile_count);
      allocated.commit(regions.capacity() * sizeof(Region));
      const auto& p = plan.program();
      for (auto value : p.inputs) {
        for (auto tile : p.values[value].tiles) {
          const auto& layout = p.layouts[p.tiles[tile].layout];
          std::vector<RegionDimension> dimensions;
          dimensions.reserve(layout.rank);
          allocated.commit(dimensions.capacity() * sizeof(RegionDimension));
          for (unsigned axis = 0; axis < layout.rank; ++axis)
            dimensions.push_back({layout.origin[axis], layout.shape[axis]});
          regions.emplace_back(std::move(dimensions));
        }
      }
      input_region_allocation.swap(allocated);
      input_regions.swap(regions);
    });
  }
  std::uint64_t schedule_bytes = 0;
  Status prepare_result_directory(Id vi) {
    const auto& p = plan.program();
    const auto& value = p.values[vi];
    if ((value.kind != physical::ValueKind::Produced &&
         value.kind != physical::ValueKind::Imported) ||
        !publications[vi].empty())
      return {};
    const auto& schema = *p.schemas[value.schema];
    std::array<TileIndex, 16> counts{};
    std::size_t cursor = 0;
    for (std::size_t member = 0; member < schema.tensors.size(); ++member) {
      auto grid = TileGrid::from_tensor(schema.tensors[member], p.tile_extent);
      if (!grid.ok())
        return grid.status();
      const auto count = counts[member] = grid.value().tile_count();
      if (count > value.tiles.size() - cursor)
        return {};
      for (TileIndex i = 0; i < count; ++i) {
        const auto& tile = p.tiles[value.tiles[cursor++]];
        if (tile.member != member || tile.tile_index != i ||
            tile.domain == physical::Domain::Device)
          return {};
      }
    }
    if (cursor != value.tiles.size())
      return {};
    using Member = data_internal::PreparedResultMember;
    const bool individual =
        std::any_of(counts.begin(), counts.begin() + schema.tensors.size(),
                    [](TileIndex n) { return n && n < Member::page_size; });
    const auto temporary_bytes =
        8 * sizeof(std::uint64_t) + (individual ? TileView::metadata_bytes : 0);
    auto temporary = context->budget.reserve(
        ResourceCapacity::host(temporary_bytes, temporary_bytes));
    if (!temporary.ok())
      return temporary.status();
    ResourceVector<Member> directory;
    directory.reserve(schema.tensors.size());
    cursor = 0;
    for (std::size_t member = 0; member < schema.tensors.size(); ++member) {
      const auto& spec = schema.tensors[member];
      core_internal::MetadataAllocation shape_allocation(temporary.value());
      const TensorDescriptor descriptor{spec.descriptor.element_type,
                                        spec.sample_shape()};
      shape_allocation.commit(descriptor.shape.capacity() *
                              sizeof(std::uint64_t));
      auto coverage = Footprint::all(descriptor.shape);
      if (!coverage.ok())
        return coverage.status();
      if (counts[member] >= Member::page_size) {
        struct Source {
          const physical::Program& program;
          const Id* tiles;
          unsigned width_axis;
          bool spatial;
        };
        const Source source{p, value.tiles.data() + cursor,
                            static_cast<unsigned>(spec.batch_axes.size() +
                                                  spec.layout.width_axis),
                            spec.layout.spatial};
        auto prepared = Member::prepare(
            coverage.take_value(), descriptor, counts[member], &source,
            [](const void* context, std::size_t index) -> Member::Geometry {
              const auto& source = *static_cast<const Source*>(context);
              const auto& tile = source.program.tiles[source.tiles[index]];
              const auto& layout = source.program.layouts[tile.layout];
              return {layout.origin,
                      layout.shape,
                      layout.strides,
                      layout.byte_offset,
                      tile.bytes,
                      layout.rank,
                      source.spatial && source.program.tile_extent >
                                            layout.shape[source.width_axis]};
            });
        if (!prepared.ok())
          return prepared.status();
        directory.push_back(prepared.take_value());
        cursor += counts[member];
        continue;
      }
      auto& entry = directory.emplace_back(coverage.take_value());
      for (TileIndex i = 0; i < counts[member]; ++i) {
        const auto& tile = p.tiles[value.tiles[cursor++]];
        TileView view(temporary.value(), p.layouts[tile.layout], true, 0);
        const bool padded =
            spec.layout.spatial &&
            p.tile_extent > view.region
                                .dimensions()[spec.batch_axes.size() +
                                              spec.layout.width_axis]
                                .extent;
        auto status = entry.append(descriptor, view.region, view.layout,
                                   tile.bytes, padded);
        if (!status.ok())
          return status;
      }
    }
    publications[vi] = std::move(directory);
    return {};
  }
  std::size_t maximum_reads = 0, maximum_writes = 0, maximum_calls = 0;
  std::uint32_t maximum_cpu_tasks = 1;
  std::array<std::uint32_t, 2> maximum_lanes{1, 0};
  std::uint32_t cpu_group = 1, max_tasks_in_call = 0;
  bool linear_reader_range = false;
  bool balance_ready = false;
  bool adaptive_group = false;
  bool throughput_group = false;
  InlineCpu inline_cpu = InlineCpu::Off;
  HostOutputInitialization initialization = HostOutputInitialization::FullCopy;
  bool fast_cpu_cancel = true;
  bool private_host_scratch = false;
  bool lane_credits = false, compact_work = false;
  std::uint32_t automatic_credit_lanes = 0;
};

// Owned by one coordinator. Its accepted Run stays alive until wait_idle()
// acknowledges that the observer returned and released its delivery record.
class ObserverWorker final {
 public:
  ~ObserverWorker() { close(); }
  void close() noexcept;
  void submit(RunState* run);
  void wait_idle();

 private:
  void serve();
  std::mutex mutex_;
  std::condition_variable changed_;
  std::thread thread_;
  RunState* job_ = nullptr;
  bool stopping_ = false;
};

struct RunState : std::enable_shared_from_this<RunState> {
  struct Frame;
  // CPU packet members borrow one lane sequentially. Each asynchronous GPU
  // invocation owns its lane until the terminal completion is consumed.
  struct LaneInvocation {
    ps_kernel_layout_v8* local_layouts = nullptr;
    ps_kernel_invocation_v8 invocation{};
    ps_kernel_invocation_v9 invocation_v9{};
    std::vector<ps_kernel_const_view_v8> inputs;
    std::vector<std::uint64_t> input_objects;
    std::vector<ps_kernel_mutable_view_v8> outputs;
    std::array<ps_kernel_scratch_v8, 3> scratch{};
  };
  struct Work {
    RunState* run = nullptr;
    Frame* frame = nullptr;
    std::uint32_t lane = 0;
    Submission submission;
    ps_kernel_status_v8 status{};
    ps_kernel_completion_v8 gpu_completion{};
    ExecutionTaskTiming timing;
    std::uint32_t group_size = 1;
    std::uint8_t next_member = 0;
    bool group_end = true;
    std::uint64_t cpu_end_ns = 0;
    bool root_rejected = false;
    bool busy = false, done = false, completion_fault = false,
         timing_reported = false;
  };
  struct Frame {
    explicit Frame(RunState& owner, Id block, Incoming incoming);
    ~Frame() noexcept;
    void release_readers(Id task);
    void update_head_wait(bool aborting = false);
    void abort(const Status& status);
    void begin_abort() noexcept;
    void finish_drain() noexcept;
    std::optional<std::chrono::steady_clock::time_point> head_started;
    void release_tile(Id tile);
    RunState& run;
    Id block;
    FairAdmission::Waiter cpu_waiter, gpu_waiter;
    core_internal::MetadataAllocation allocation;
    TaskSchedule schedule;
    core_internal::MetadataAllocation tile_allocation, identity_allocation;
    BlockMemory memory;
    std::vector<TileOwner> tiles;
    ResourceVector<std::uint8_t> cached;
    ResourceVector<std::pair<TileKey, TileCache::Owner>> candidates;
    std::vector<std::shared_ptr<ValueIdentity>> identities;
    std::vector<ResultRef> canonical;
    std::vector<std::uint32_t> holds;
    std::vector<Work> work;
    std::vector<LaneInvocation> invocations;
    ResourceVector<ps_kernel_const_view_v8> shared_views;
    ResourceVector<std::uint64_t> shared_objects;
    bool shared_bound = false;
    void bind_shared_reads();
    ps_kernel_const_view_v8 read_view(const physical::ReadDesc& read,
                                      const ps_kernel_layout_v8* layout) const;
    std::size_t shared_readers = 0;
    Status completion;
    std::vector<ps_kernel_layout_v8> invocation_layouts;
    ResourceVector<DeliveryRecord> exports;
    ResourceMap<ResultRef> final_results;
    std::size_t skipped = 0;
  };
  std::shared_ptr<const PreparedState> prepared;
  ExecutionOptions options;
  CancellationToken cancellation;
  CancellationSource stop;
  const CancellationToken stop_token = stop.token();
  std::array<const std::atomic<bool>*, 2> cpu_cancel_flags{};
  ps_kernel_cancellation_v8 cpu_cancellation{};
  void bind_cpu_cancellation() noexcept {
    const auto user = core_internal::CancellationPoll::borrow(cancellation);
    if (user.size > 1)
      return;
    // This nonmoving Run owns both source tokens until all accepted work is
    // drained. Only synchronous CPU invocations receive these raw flag views.
    cpu_cancel_flags[0] =
        core_internal::CancellationPoll::borrow(stop_token).flags[0];
    if (!user.size) {
      cpu_cancellation = {
          cpu_cancel_flags[0], [](const void* p) -> std::uint32_t {
            return static_cast<const std::atomic<bool>*>(p)->load(
                std::memory_order_acquire);
          }};
    } else {
      cpu_cancel_flags[1] = user.flags[0];
      cpu_cancellation = {
          cpu_cancel_flags.data(), [](const void* p) -> std::uint32_t {
            const auto* flags = static_cast<const std::atomic<bool>* const*>(p);
            return flags[1]->load(std::memory_order_acquire) ||
                   flags[0]->load(std::memory_order_acquire);
          }};
    }
  }
  ResourceLease metadata;
  std::uint64_t frame_metadata = 0;
  Incoming initial;
  std::vector<std::shared_ptr<ValueIdentity>> input_identities;
  std::uint64_t id = 0, activation = 0, submission = 0, sequence = 0;
  std::uint64_t remaining_work = 0, remaining_stages = 0;
  std::mutex work_mutex;
  std::unique_ptr<core_internal::WorkCredits> work_credits;
  ResourceWork issued_work;
  ps_kernel_status_v8 work_failure{};
  Status admission_failure, root_work_failure;
  std::atomic<bool> work_rejected{false};
  const std::chrono::steady_clock::time_point epoch =
      std::chrono::steady_clock::now();
  std::uint32_t lanes = 1, gpu_lanes = 0, cpu_group = 1;
  // Coordinator-owned issue width. cpu_group fixes the stride of lane storage.
  std::uint32_t issue_group = 1;
  bool use_automatic_credits = false;
  std::mutex mutex;
  std::condition_variable changed, terminal_changed;
  bool terminal = false;
  Status abort_status, block_status;
  ExecutionResult result;
  std::shared_ptr<DiagnosticsState> diagnostics;
  std::thread::id delivery_id;
  std::vector<std::optional<DeliveryRecord>> records;
  std::size_t record_head = 0, record_count = 0, delivery_pending = 0;
  bool delivery_closed = false, delivery_stop = false, delivery_error = false;
  std::uint64_t delivery_failed_sequence = 0, delivery_failed_call = 0;
  std::atomic<std::uint64_t> observer_queue_wait{0}, observer_invoke{0},
      observer_deliveries{0};

  const physical::Program& program() const { return prepared->plan.program(); }
  std::uint64_t elapsed(std::chrono::steady_clock::time_point time =
                            std::chrono::steady_clock::now()) const noexcept {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(time - epoch)
            .count());
  }
  bool admission_changed = false;
  FairAdmission::Wake admission_wake() noexcept {
    return {&mutex, &changed, &admission_changed};
  }
  bool cancel() noexcept {
    std::lock_guard<std::mutex> lock(mutex);
    if (terminal)
      return false;
    const bool changed_stop = stop.cancel();
    changed.notify_all();
    return changed_stop;
  }
  void observe(const Status& status) {
    if (priority(status) > priority(abort_status))
      copy_status(&abort_status, status);
  }
  ErrorCode poll() {
    const bool cancelled = cancellation.cancelled() || stop_token.cancelled();
    const bool current = prepared->plan.current();
    std::lock_guard<std::mutex> lock(mutex);
    if (delivery_error) {
      Status error{ErrorCode::OperationFailed,
                   {},
                   FailureReason::HostException};
      error.detail.origin = FailureOrigin::Observer;
      error.detail.scope = FailureScope::Run;
      error.detail.node_id = delivery_failed_call;
      error.detail.call_sequence = delivery_failed_sequence;
      observe(std::move(error));
      delivery_error = false;
      --delivery_pending;
    }
    {
      std::lock_guard<std::mutex> work_lock(work_mutex);
      if (!root_work_failure.ok())
        observe(root_work_failure);
    }
    if (cancelled)
      observe({ErrorCode::Cancelled, {}});
    else if (!current)
      observe({ErrorCode::Stale, {}});
    return abort_status.code;
  }
  void fold_work_locked() noexcept {
    if (work_credits) {
      const auto used = work_credits->fold();
      remaining_work -= used;
      issued_work.work += used;
    }
  }
  ps_kernel_status_v8 admit(std::uint64_t amount, std::uint64_t stages,
                            Work* source = nullptr) noexcept {
    std::lock_guard<std::mutex> lock(work_mutex);
    if (work_failure.code) {
      if (source)
        source->root_rejected = true;
      return work_failure;
    }
    if (work_credits) {
      if (!amount && !stages)
        return {};
      if (source && !stages &&
          work_credits->refill(source->lane, amount, remaining_work))
        return {};
      // Freeze accepted lane debits before testing either Run limit or
      // latching a Root rejection. Refills cannot pass this Run lock.
      fold_work_locked();
    }
    const auto reject = [&](FailureReason reason) {
      work_failure =
          kernel_failure(ErrorCode::ResourceExhausted, nullptr, reason);
      root_work_failure.code = ErrorCode::ResourceExhausted;
      root_work_failure.reason = reason;
      root_work_failure.detail.origin = FailureOrigin::Resource;
      root_work_failure.detail.scope = FailureScope::Run;
      if (source) {
        source->root_rejected = true;
        root_work_failure.detail.task_id = source->submission.task;
        const auto call = program().tasks[source->submission.task].call;
        root_work_failure.detail.node_id =
            call == physical::none ? 0 : program().calls[call].source_call;
      }
      work_rejected.store(true, std::memory_order_release);
      return work_failure;
    };
    if (amount > remaining_work || stages > remaining_stages) {
      return reject(amount > remaining_work ? FailureReason::WorkLimit
                                            : FailureReason::StageLimit);
    }
    if (!prepared->context->budget.try_consume({amount, stages},
                                               admission_failure))
      return reject(admission_failure.reason);
    remaining_work -= amount;
    remaining_stages -= stages;
    issued_work.work += amount;
    issued_work.stages += stages;
    return {};
  }
  bool charge(std::uint64_t amount) {
    const auto status = admit(amount, 0);
    if (!status.code)
      return true;
    std::lock_guard<std::mutex> lock(work_mutex);
    observe(root_work_failure);
    return false;
  }
  void publish_diagnostics() noexcept {
    std::lock_guard<std::mutex> lock(diagnostics->mutex);
    {
      std::lock_guard<std::mutex> work_lock(work_mutex);
      fold_work_locked();
      result.diagnostics.issued_work = issued_work;
    }
    result.diagnostics.memory = diagnostics->memory.snapshot();
    result.diagnostics.metadata = diagnostics->metadata_observation->snapshot();
    result.diagnostics.observer_queue_wait_ns = observer_queue_wait.load();
    result.diagnostics.observer_invoke_ns = observer_invoke.load();
    result.diagnostics.observer_deliveries = observer_deliveries.load();
    diagnostics->snapshot = result.diagnostics;
  }
  void record_task(Work* item, ErrorCode code) noexcept;
  void record_issue(physical::Backend backend, bool rejected = false,
                    unsigned tasks = 1) noexcept;
  void record_call(const CallRetirement& record) noexcept;
  void deliver();
  void enqueue(DeliveryRecord record, bool last_record);
  void settle_delivery();
  Result<ResultRef> value(const Frame& frame, Id value,
                          const TileRequest* selection = nullptr);
  const Status& execute_block(Frame* frame);
  void run(ObserverWorker& observer) noexcept;
  static CpuWork acquire(void* pointer, std::size_t available) noexcept;
  static void invoke_packet_member(void* pointer) noexcept;
  static void complete_group(void* pointer) noexcept;
  static void invoke(void* pointer) noexcept;
  static void complete(void* pointer) noexcept;
  static void complete_gpu(void* pointer, ps_kernel_completion_key_v8 key,
                           const ps_kernel_status_v8* status) noexcept;
  static void report_timing(void* pointer, ps_kernel_completion_key_v8 key,
                            const ps_kernel_device_timing_v8* timing) noexcept;
  static ps_kernel_status_v8 consume_after_miss(void* context,
                                                std::uint64_t work,
                                                std::uint64_t stages) noexcept {
    auto& item = *static_cast<Work*>(context);
    auto status = item.run->admit(work, stages, &item);
    if (status.code)
      item.run->changed.notify_all();
    return status;
  }
  static void bind(Work* item, Submission submission,
                   std::uint64_t packet_submit_ns = 0) noexcept;
  static void bind_views(Work& item) noexcept;
  void submit_gpu(Work* item);
};

// NOLINTBEGIN(whitespace/indent_namespace)
RunState::Frame::Frame(RunState& owner, Id block_id, Incoming incoming)
    : run(owner),
      block(block_id),
      cpu_waiter(owner.prepared->context->cpu_admission,
                 owner.admission_wake()),
      gpu_waiter(owner.prepared->context->gpu_admission,
                 owner.admission_wake()),
      allocation(owner.metadata),
      schedule(owner.program(), block_id, owner.id, owner.activation,
               owner.submission, owner.sequence, owner.metadata,
               owner.prepared->range_first_task != nullptr,
               owner.prepared->code),
      tile_allocation(std::move(incoming.tile_allocation)),
      identity_allocation(std::move(incoming.identity_allocation)),
      tiles(std::move(incoming.tiles)),
      cached(ResourceAllocator<std::uint8_t>(owner.prepared->context->budget)),
      candidates(ResourceAllocator<std::pair<TileKey, TileCache::Owner>>(
          owner.prepared->context->budget)),
      identities(std::move(incoming.identities)) {
  // NOLINTEND
  const auto& p = run.program();
  canonical.resize(p.values.size());
  allocation.commit(canonical.capacity() * sizeof(canonical[0]));
  holds.resize(p.tiles.size());
  allocation.commit(holds.capacity() * sizeof(holds[0]));
  work.resize(owner.lanes * owner.cpu_group + owner.gpu_lanes);
  allocation.commit(work.capacity() * sizeof(work[0]));
  invocations.resize(owner.lanes + owner.gpu_lanes);
  allocation.commit(invocations.capacity() * sizeof(invocations[0]));
  if (owner.prepared->range_first_task) {
    const auto stride =
        owner.prepared->maximum_reads + owner.prepared->maximum_writes;
    invocation_layouts.resize(invocations.size() * stride);
    allocation.commit(invocation_layouts.capacity() *
                      sizeof(invocation_layouts[0]));
    for (std::size_t i = 0; i < invocations.size(); ++i)
      invocations[i].local_layouts = invocation_layouts.data() + i * stride;
  }
  auto identity_batch = allocate_frame_identities(
      run.prepared->context->budget, run.prepared->produced_identities);
  std::size_t next_identity = 0;
  for (Id vi = 0; vi < p.values.size(); ++vi) {
    const auto& value = p.values[vi];
    if (value.kind == physical::ValueKind::Input) {
      identities[vi] = run.input_identities[vi];
    } else if (value.kind == physical::ValueKind::Imported &&
               value.owner == block) {
      // Import preserves the input association seen by kernels, but its COPY
      // storage is exported as a distinct Result object.
      auto identity = make_identity(run.prepared->context->budget, vi);
      if (!identity.ok())
        throw identity.status();
      identities[vi] = identity.take_value();
      identities[vi]->object =
          run.input_identities[value.import_source]->object;
    } else if (value.kind == physical::ValueKind::Produced &&
               p.calls[value.owner].block == block) {
      std::shared_ptr<ValueIdentity> entry;
      if (identity_batch)
        entry = {identity_batch, &identity_batch->values[next_identity++]};
      auto identity = make_identity(run.prepared->context->budget, vi, nullptr,
                                    std::move(entry));
      if (!identity.ok())
        throw identity.status();
      identities[vi] = identity.take_value();
    }
  }
  auto& cache = run.prepared->context->tile_cache;
  ResourceVector<TileKey> keys;
  if (cache.limit() && p.blocks.size() == 1) {
    // Both the caller's token and Context shutdown / PhysicalRunHandle
    // cancellation interrupt fingerprinting, including within a single very
    // large input.
    const auto check = [&] {
      if (run.poll() != ErrorCode::Ok)
        throw run.abort_status;
    };
    try {
      ResourceAllocationScope scope(run.prepared->context->budget);
      keys = tile_keys(
          run.prepared->plan, block,
          [&](Id id) {
            const auto& owner = tiles[id];
            return owner.storage ? cache.input_key(owner.storage, owner.offset,
                                                   p.tiles[id].bytes, check)
                                 : TileKey{};
          },
          check);
      cached.resize(p.tasks.size());
      for (auto task : p.blocks[block].tasks) {
        const auto& writes = p.tasks[task].writes;
        if (writes.empty() || keys[writes[0]] == TileKey{})
          continue;
        // All outputs of one native invocation must hit together. Roll back
        // partial hits before any Result builds an owning envelope.
        bool hit = true;
        for (auto id : writes) {
          auto backing = cache.find(keys[id]);
          if (!backing) {
            hit = false;
            break;
          }
          tiles[id] = {std::move(backing), 0};
        }
        cached[task] = hit;
        if (!hit)
          for (auto id : writes)
            tiles[id] = {};
      }
    } catch (const std::bad_alloc&) {
      keys = {};
      cache.clear();  // Optional indexing must not prevent ordinary execution.
    }
  }
  ResourceAdmissionFailure failure;
  std::uint64_t allocations = 0;
  auto allocate = [&] {
    return BlockMemory::allocate(
        p, block, run.lanes, run.prepared->context->budget, run.gpu_lanes,
        run.prepared->native ? &*run.prepared->native : nullptr, &failure,
        &allocations,
        std::shared_ptr<MemoryObservation>(run.diagnostics,
                                           &run.diagnostics->memory),
        cached, run.prepared->initialization,
        run.prepared->blocks[block].host_output_count,
        run.prepared->private_host_scratch && !run.prepared->native,
        run.options.on_call_retired ? PrivateHostRange{}
                                    : run.prepared->private_outputs);
  };
  auto allocated = allocate();
  if (!allocated.ok() && cache.limit() &&
      allocated.status().code == ErrorCode::ResourceExhausted) {
    cache.clear();
    ResourceVector<TileKey>().swap(keys);
    allocated = allocate();
  }
  run.result.diagnostics.allocation_count += allocations;
  if (!allocated.ok()) {
    run.result.diagnostics.last_block_admission_failure = BlockAdmissionFailure{
        block, run.activation, allocated.status().code, failure};
    throw allocated.status();
  }
  memory = allocated.take_value();
  // Keep candidates private until the block and Run have succeeded. Capturing
  // the unpublished owner here also covers intermediates retired before RET.
  std::uint64_t candidate_bytes = 0;
  if (!keys.empty()) {
    for (auto task : p.blocks[block].tasks)
      for (auto id : p.tasks[task].writes) {
        if (keys[id] == TileKey{} || cached[task])
          continue;
        auto owner = memory.unpublished(id);
        if (owner && owner->capacity() <= cache.limit() - candidate_bytes) {
          candidate_bytes += owner->capacity();
          try {
            candidates.emplace_back(keys[id], std::move(owner));
          } catch (const std::bad_alloc&) {
            candidate_bytes = cache.limit();
          }
        }
      }
  }
  core_internal::MetadataAllocation root_allocation(owner.metadata);
  std::vector<std::uint8_t> roots(p.tiles.size());
  root_allocation.commit(roots.capacity() * sizeof(roots[0]));
  auto keep = [&](Id value) {
    for (auto tile : p.values[value].tiles)
      roots[tile] = true;
  };
  const auto& b = p.blocks[block];
  if (b.condition != physical::none)
    keep(b.condition);
  for (const auto& edge : b.edges) {
    for (std::size_t argument = 0; argument < edge.arguments.size();
         ++argument) {
      const auto& source = p.values[edge.arguments[argument]];
      const auto& target = p.values[p.blocks[edge.target].arguments[argument]];
      std::size_t cursor = 0;
      for (auto tile : target.tiles) {
        const auto& to = p.tiles[tile];
        while (p.tiles[source.tiles[cursor]].member != to.member ||
               p.tiles[source.tiles[cursor]].tile_index != to.tile_index)
          ++cursor;
        roots[source.tiles[cursor]] = true;
      }
    }
    for (auto value : edge.live_values)
      keep(value);
  }
  if (b.end == physical::EndKind::Return) {
    for (const auto& named : run.prepared->plan.outputs()) {
      const auto& selection =
          run.prepared->plan.output_requests().at(named.first);
      for (auto tile : p.values[b.return_values[named.second]].tiles) {
        auto member = selection.members.find(p.tiles[tile].member);
        if (member != selection.members.end() &&
            member->second.contains(p.tiles[tile].tile_index))
          roots[tile] = true;
      }
    }
  }
  for (Id tile = 0; tile < roots.size(); ++tile)
    holds[tile] = roots[tile];
  if (run.prepared->linear_reader_range) {
    for (const auto& read : run.prepared->range_first_task->reads)
      for (std::size_t i = 0; i < p.tasks.size(); ++i)
        ++holds[read.tile + i];
  } else {
    const auto& shared = run.prepared->shared_reads;
    shared_readers = shared.count;
    for (auto task : b.tasks)
      if (!shared.contains(task) || task == shared.first)
        run.prepared->for_each_reader(task, [&](Id tile) { ++holds[tile]; });
  }
  for (auto call : b.calls)
    for (auto value : p.calls[call].returns)
      for (auto tile : p.values[value].tiles)
        ++holds[tile];
  for (Id tile = 0; tile < tiles.size(); ++tile)
    if (!holds[tile])
      tiles[tile] = {};
  for (std::size_t i = 0; i < work.size(); ++i) {
    work[i].run = &run;
    work[i].frame = this;
    work[i].lane = static_cast<std::uint32_t>(i / owner.cpu_group);
  }
  for (auto& inv : invocations) {
    inv.inputs.reserve(run.prepared->maximum_reads);
    allocation.commit(inv.inputs.capacity() * sizeof(inv.inputs[0]));
    inv.input_objects.reserve(run.prepared->maximum_reads);
    allocation.commit(inv.input_objects.capacity() *
                      sizeof(inv.input_objects[0]));
    inv.outputs.reserve(run.prepared->maximum_writes);
    allocation.commit(inv.outputs.capacity() * sizeof(inv.outputs[0]));
  }
  completion.message.reserve(PS_KERNEL_MESSAGE_CAPACITY_V8);
  static_assert(sizeof(std::string) < PS_KERNEL_MESSAGE_CAPACITY_V8);
  allocation.commit(completion.message.capacity() + 1);
  // These envelopes remain private while their backing is writable. Building
  // every directory and ownership wrapper here makes retirement
  // allocation-free.
  ResourceAllocationScope scope(run.prepared->context->budget);
  if (run.options.on_call_retired) {
    exports = ResourceVector<DeliveryRecord>(
        ResourceAllocator<DeliveryRecord>(run.prepared->context->budget));
    exports.resize(b.calls.size());
    for (auto& record : exports)
      record = DeliveryRecord(run.metadata);
    for (std::size_t ordinal = 0; ordinal < b.calls.size(); ++ordinal)
      for (auto vi : p.calls[b.calls[ordinal]].returns) {
        auto exported = run.value(*this, vi);
        if (!exported.ok())
          throw exported.status();
        exports[ordinal].record.values.emplace(vi, exported.take_value());
      }
  }
  final_results = make_resource_map<ResultRef>(run.prepared->context->budget);
  if (b.end == physical::EndKind::Return) {
    for (const auto& output : run.prepared->plan.outputs()) {
      auto returned =
          run.value(*this, b.return_values[output.second],
                    &run.prepared->plan.output_requests().at(output.first));
      if (!returned.ok())
        throw returned.status();
      final_results.emplace(output.first, returned.take_value());
    }
  }
  // A complete canonical object may cross an edge only while that edge keeps
  // all of its original tiles live. Partial aliases carry identity alone.
  for (const auto& edge : b.edges) {
    for (std::size_t i = 0; i < edge.arguments.size(); ++i) {
      const auto source = edge.arguments[i];
      const auto target = p.blocks[edge.target].arguments[i];
      if (identities[source] &&
          complete_identity(p, *identities[source], target))
        canonical[source] = identities[source]->canonical.lock();
    }
    for (auto source : edge.live_values)
      if (identities[source] &&
          complete_identity(p, *identities[source], source))
        canonical[source] = identities[source]->canonical.lock();
  }
  // Optional lane metadata may use capacity left after this frame is built.
  // Grant it only to a single terminal block, before any worker can observe it.
  if (run.use_automatic_credits) {
    auto credits = core_internal::WorkCredits::create(
        run.prepared->context->budget, run.lanes, true);
    if (credits.ok())
      run.work_credits = credits.take_value();
  }
  const auto& shared = run.prepared->shared_reads;
  if (shared.count) {
    // This optional cache may use the budget left after mandatory Frame
    // allocations. Without it every lane can still bind its original reads.
    const auto length = shared.width * (shared.rotating ? 2 : 1);
    try {
      ResourceVector<ps_kernel_const_view_v8> views(length);
      ResourceVector<std::uint64_t> objects(length);
      shared_views = std::move(views);
      shared_objects = std::move(objects);
    } catch (const std::bad_alloc&) {
      // Both local allocations unwind before ordinary lane binding.
    }
  }
  schedule.admitted();
}
void RunState::Frame::update_head_wait(bool aborting) {
  const auto now = std::chrono::steady_clock::now();
  auto& d = run.result.diagnostics;
  if (head_started) {
    const auto elapsed = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now -
                                                             *head_started)
            .count());
    d.current_head_wait_ns = elapsed;
    if (aborting || schedule.aborted()) {
      d.unfinished_head_wait_ns += elapsed;
      head_started.reset();
    } else if (!schedule.head_waiting()) {
      d.retirement_head_wait_ns += elapsed;
      d.peak_retirement_head_wait_ns =
          std::max(d.peak_retirement_head_wait_ns, elapsed);
      head_started.reset();
    }
    if (!head_started)
      d.current_head_wait_ns = 0;
  }
  if (!head_started && !aborting && schedule.head_waiting())
    head_started = now;
}
RunState::Frame::~Frame() noexcept {
  run.prepared->context->cpu_admission.cancel(cpu_waiter);
  run.prepared->context->gpu_admission.cancel(gpu_waiter);
  update_head_wait(true);
  if (std::any_of(work.begin(), work.end(),
                  [](const Work& item) { return item.busy; })) {
    begin_abort();
    run.publish_diagnostics();
  }
  // Unwinding must not free borrowed views, scratch or payload before workers
  // publish their terminal events, even when coordinator allocation fails.
  std::unique_lock<std::mutex> lock(run.mutex);
  run.changed.wait(lock, [&] {
    return std::all_of(work.begin(), work.end(), [](const Work& item) {
      return !item.busy || item.done;
    });
  });
  unsigned returned_credits = 0;
  for (auto& item : work) {
    if (!item.busy)
      continue;
    item.timing.consumed_ns = run.elapsed();
    // The completion message was reserved before issue. This also preserves
    // terminal accounting when coordinator work unwinds exceptionally.
    assign_kernel_status(&completion, item.status);
    run.record_task(&item, completion.code);
    item.busy = false;
    if (item.lane >= run.lanes)
      ++returned_credits;
  }
  lock.unlock();
  run.prepared->context->release_gpu(returned_credits);
  finish_drain();
}
void RunState::Frame::begin_abort() noexcept {
  auto& timing = run.result.diagnostics.abort_drain;
  if (!timing) {
    std::uint32_t inflight = 0;
    for (const auto& item : work)
      inflight += item.busy;
    timing = ExecutionDrainTiming{block, run.activation, run.elapsed(),
                                  0,     inflight,       false};
  }
}
void RunState::Frame::abort(const Status& status) {
  run.prepared->context->cpu_admission.cancel(cpu_waiter);
  run.prepared->context->gpu_admission.cancel(gpu_waiter);
  begin_abort();
  run.observe(status);
  schedule.abort(status);
}
void RunState::Frame::finish_drain() noexcept {
  auto& timing = run.result.diagnostics.abort_drain;
  if (timing && !timing->finished) {
    timing->completed_ns = run.elapsed();
    timing->finished = true;
  }
}
void RunState::Frame::release_tile(Id tile) {
  if (!--holds[tile]) {
    // Only published private backing may be released here. On a skipped
    // consumer the producer can still be in flight and owns its output.
    if (tiles[tile].host_data && !tiles[tile].storage)
      memory.discard(tile);
    tiles[tile] = {};
  }
}
void RunState::Frame::release_readers(Id task) {
  const auto& shared = run.prepared->shared_reads;
  if (shared.contains(task)) {
    // The last settled, skipped or cached consumer drops the common hold.
    if (--shared_readers)
      return;
    task = shared.first;
  }
  run.prepared->for_each_reader(task, [&](Id tile) { release_tile(tile); });
}
CpuWork RunState::acquire(void* pointer, std::size_t available) noexcept {
  auto* first = static_cast<Work*>(pointer);
  const auto& run = *first->run;
  auto limit = std::min<std::size_t>(available, run.issue_group);
  if (run.prepared->throughput_group &&
      run.prepared->context->executing_runs.load(std::memory_order_relaxed) > 1)
    limit = std::min<std::size_t>(limit, 4);
  unsigned count = 0;
  auto& schedule = first->frame->schedule;
  if (run.prepared->balance_ready && limit > 1) {
    const auto share = schedule.queued_cpu_tasks() / run.lanes;
    limit = std::min(limit, std::max<std::size_t>(1, share));
  }
  if (schedule.ordered_cpu() && limit > 1) {
    const auto packet =
        schedule.issue_cpu_packet(limit, first->run->work_rejected);
    auto key = packet.first;
    const auto submitted = first->run->elapsed();
    for (; count < packet.count; ++count, ++key.submission) {
      bind(first + count, {key, packet.tasks[count], packet.wait}, submitted);
      first[count].group_end = false;
    }
  } else {
    Id group_call = physical::none;
    while (count < limit &&
           !first->run->work_rejected.load(std::memory_order_acquire)) {
      if (count) {
        const auto next = schedule.next_ready(physical::Backend::Cpu);
        if (next == physical::none ||
            first->run->program().tasks[next].call != group_call)
          break;
      }
      auto submission = schedule.issue_next(physical::Backend::Cpu);
      if (!submission)
        break;
      if (!count)
        group_call = first->run->program().tasks[submission->task].call;
      bind(first + count, *submission);
      first[count].group_end = false;
      ++count;
    }
  }
  if (!count)
    return {};
  static_assert(throughput_cpu_group <= UINT8_MAX);
  first->group_size = count;
  first->next_member = 0;
  first[count - 1].group_end = true;
  if (count == 1)
    return {first, invoke, complete, 1};
  return {first, invoke_packet_member, complete_group, count};
}

void RunState::invoke_packet_member(void* pointer) noexcept {
  auto* first = static_cast<Work*>(pointer);
  auto& member = first[first->next_member++];
  invoke(&member);
  member.cpu_end_ns = first->run->elapsed();
}

void RunState::complete_group(void* pointer) noexcept {
  auto* first = static_cast<Work*>(pointer);
  auto& run = *first->run;
  std::lock_guard<std::mutex> lock(run.mutex);
  auto notified = run.elapsed();
  for (unsigned i = 0; i < first->group_size; ++i) {
    first[i].timing.completion_ns = notified;
    first[i].done = true;
  }
  run.changed.notify_all();
}
void RunState::bind(Work* pointer, Submission submission,
                    std::uint64_t packet_submit_ns) noexcept {
  auto& item = *pointer;
  auto& self = *item.run;
  auto& frame = *item.frame;
  item.submission = submission;
  const auto& p = self.program();
  const auto& task = p.tasks[submission.task];
  item.timing = {};
  item.cpu_end_ns = 0;
  item.timing.activation = submission.key.activation;
  item.timing.submission = submission.key.submission;
  item.timing.block = frame.block;
  item.timing.task = submission.task;
  item.timing.call = task.call;
  item.timing.source_call =
      task.call == physical::none ? 0 : p.calls[task.call].source_call;
  item.timing.backend = p.placements[task.placement].backend;
  item.timing.ready_ns = self.elapsed(frame.schedule.ready_at(submission.task));
  if (item.timing.backend == physical::Backend::Gpu) {
    bind_views(item);
    item.completion_fault = false;
    item.timing_reported = false;
    item.gpu_completion = {
        &item,
        {submission.key.run, submission.key.activation,
         submission.key.submission},
        complete_gpu,
        self.options.trace_capacity ? report_timing : nullptr};
  }
  item.status = {};
  item.done = false;
  item.busy = true;
  item.timing.submit_ns = packet_submit_ns ? packet_submit_ns : self.elapsed();
  const auto wait = submission.wait;
  item.timing.lane_wait_ns = wait.lane_ns;
  item.timing.context_wait_ns = wait.context_ns;
  item.timing.coordinator_delay_ns = item.timing.submit_ns -
                                     item.timing.ready_ns - wait.lane_ns -
                                     wait.context_ns;
}
ps_kernel_const_view_v8 RunState::Frame::read_view(
    const physical::ReadDesc& read, const ps_kernel_layout_v8* layout) const {
  const auto& tile = run.program().tiles[read.tile];
  const auto& owner = tiles[read.tile];
  return {owner.allocation(),
          owner.device ? owner.device->size() : tile.bytes,
          (owner.device ? owner.offset : 0) +
              run.program().layouts[read.layout].byte_offset,
          layout,
          static_cast<std::uint32_t>(tile.domain),
          read.port,
          tile.member,
          0,
          tile.tile_index};
}

void RunState::Frame::bind_shared_reads() {
  // The first eligible consumer establishes readiness of the entire set.
  // Fill before queue publication, outside the admission lock.
  const auto& shared = run.prepared->shared_reads;
  const auto& base = run.program().tasks[shared.first].reads;
  for (std::size_t i = 0; i < base.size(); ++i) {
    const auto& read = base[i];
    shared_views[i] = read_view(read, &run.prepared->layouts[read.layout]);
    shared_objects[i] =
        identities[run.program().tiles[read.tile].value]->object;
  }
  if (shared.rotating) {
    std::copy_n(shared_views.begin(), shared.width,
                shared_views.begin() + shared.width);
    std::copy_n(shared_objects.begin(), shared.width,
                shared_objects.begin() + shared.width);
  }
  shared_bound = true;
}

// Input reader holds survive through settlement of this task. Its output
// slots have one writer and its scratch belongs to this lane until completion.
// Those owners are stable while a CPU worker constructs the borrowed views.
void RunState::bind_views(Work& item) noexcept {
  auto& self = *item.run;
  auto& frame = *item.frame;
  const auto& p = self.program();
  const auto& task = p.tasks[item.submission.task];
  auto& lane = frame.invocations[item.lane];
  // Generated and interpreted task indices bind to the same live lane storage.
  struct ViewBuilder {
    Frame& frame;
    LaneInvocation& lane;
    const physical::Program& program;
    const PreparedState& prepared;
    Id task;
    ps_kernel_layout_v8* local;

    const ps_kernel_layout_v8* layout(Id id) {
      if (!local)
        return &prepared.layouts[id];
      *local = kernel_layout(program.layouts[id]);
      return local++;
    }
    void read(Id tile, Id layout_id, Id port) {
      lane.inputs.push_back(
          frame.read_view({port, tile, layout_id}, layout(layout_id)));
      lane.input_objects.push_back(
          frame.identities[program.tiles[tile].value]->object);
    }
    void write(Id id, Id ordinal) {
      const auto& tile = program.tiles[id];
      auto* allocation = tile.domain == physical::Domain::Device
                             ? frame.memory.device_tile(id)->handle()
                             : static_cast<void*>(frame.memory.host_output(id));
      const auto port =
          lane.local_layouts
              ? ordinal
              : prepared
                    .binding_ids[prepared.task_bindings[task].ports + ordinal];
      lane.outputs.push_back(
          {allocation, tile.bytes, program.layouts[tile.layout].byte_offset,
           layout(tile.layout), static_cast<std::uint32_t>(tile.domain), port,
           tile.member, 0, tile.tile_index});
    }
  } views{
      frame, lane, p, *self.prepared, item.submission.task, lane.local_layouts};
  lane.invocation = {};
  lane.inputs.clear();
  lane.input_objects.clear();
  lane.outputs.clear();
  const auto& shared = self.prepared->shared_reads;
  const bool shared_inputs =
      !frame.shared_views.empty() && shared.contains(item.submission.task);
  if (self.prepared->code) {
    self.prepared->code->bindings(
        item.submission.task, &views,
        [](void* v, Id tile, Id layout_id, Id port) {
          static_cast<ViewBuilder*>(v)->read(tile, layout_id, port);
        },
        [](void* v, Id tile, Id ordinal) {
          static_cast<ViewBuilder*>(v)->write(tile, ordinal);
        });
  } else {
    if (!shared_inputs)
      for (const auto& read : task.reads)
        views.read(read.tile, read.layout, read.port);
    for (Id i = 0; i < task.writes.size(); ++i)
      views.write(task.writes[i], i);
  }
  if (shared_inputs) {
    const auto shift = shared.shift(item.submission.task);
    lane.invocation.inputs = frame.shared_views.data() + shift;
    lane.invocation.input_object_ids = frame.shared_objects.data() + shift;
  } else {
    lane.invocation.inputs = lane.inputs.data();
    lane.invocation.input_object_ids = lane.input_objects.data();
  }
  lane.invocation.input_count = static_cast<std::uint32_t>(task.reads.size());
  lane.invocation.outputs = lane.outputs.data();
  lane.invocation.output_count =
      static_cast<std::uint32_t>(lane.outputs.size());
  lane.invocation.scratch = lane.scratch.data();
  for (unsigned domain = 0; domain < 3; ++domain)
    if (task.scratch[domain])
      lane.scratch[lane.invocation.scratch_count++] = {
          domain == 1 ? frame.memory.device_scratch(item.lane)->handle()
                      : static_cast<void*>(
                            frame.memory
                                .scratch(item.lane,
                                         static_cast<physical::Domain>(domain))
                                .data()),
          task.scratch[domain], domain, 0};
  lane.invocation.parameters = task.parameters.data();
  lane.invocation.parameter_bytes = task.parameters.size();
  lane.invocation.cancellation = {
      &self, [](const void* context) -> std::uint32_t {
        const auto& run = *static_cast<const RunState*>(context);
        return run.cancellation.cancelled() || run.stop_token.cancelled();
      }};
  if (self.cpu_cancellation.is_cancelled &&
      p.placements[task.placement].backend == physical::Backend::Cpu)
    lane.invocation.cancellation = self.cpu_cancellation;
  if (task.kind != physical::TaskKind::Copy ||
      p.placements[task.placement].backend == physical::Backend::Gpu)
    self.prepared->kernels[item.submission.task].bind(&lane.invocation);
  lane.invocation_v9 = {};
  lane.invocation_v9.views = lane.invocation;
  item.root_rejected = false;
  lane.invocation_v9.work = {
      &item,
      [](void* context, std::uint64_t work,
         std::uint64_t stages) -> ps_kernel_status_v8 {
        auto& item = *static_cast<Work*>(context);
        auto& run = *item.run;
        const auto& cancel =
            item.frame->invocations[item.lane].invocation_v9.views.cancellation;
        if (cancel.is_cancelled(cancel.context))
          return kernel_failure(ErrorCode::Cancelled, "Run cancelled",
                                FailureReason::Cancelled);
        if (run.work_credits && !stages && work &&
            run.work_credits->take(item.lane, work))
          return {};
        return consume_after_miss(context, work, stages);
      }};
  if (task.kind != physical::TaskKind::Copy)
    self.prepared->kernels[item.submission.task].bind(&lane.invocation_v9);
}
void RunState::report_timing(
    void* pointer, ps_kernel_completion_key_v8 key,
    const ps_kernel_device_timing_v8* timing) noexcept {
  auto& item = *static_cast<Work*>(pointer);
  std::lock_guard<std::mutex> lock(item.run->mutex);
  const auto& expected = item.gpu_completion.key;
  if (!item.busy || item.done || item.timing_reported || !timing ||
      key.run != expected.run || key.activation != expected.activation ||
      key.submission != expected.submission) {
    item.completion_fault = true;
  } else {
    item.timing.device = *timing;
    item.timing_reported = true;
  }
}
void RunState::complete_gpu(void* pointer, ps_kernel_completion_key_v8 key,
                            const ps_kernel_status_v8* status) noexcept {
  auto& item = *static_cast<Work*>(pointer);
  auto* run = item.run;
  std::lock_guard<std::mutex> lock(run->mutex);
  const auto& expected = item.gpu_completion.key;
  if (!item.busy || item.done || key.run != expected.run ||
      key.activation != expected.activation ||
      key.submission != expected.submission) {
    // A foreign event cannot discharge the real submission's borrowing.
    item.completion_fault = true;
  } else {
    item.status = status ? *status
                         : kernel_failure(ErrorCode::Internal,
                                          "missing GPU completion status");
    item.timing.completion_ns = run->elapsed();
    item.done = true;
  }
  run->changed.notify_all();
}
void RunState::submit_gpu(Work* item) {
  auto& context = *prepared->context;
  auto& waiter = item->frame->gpu_waiter;
  if (!item->frame->schedule.has_ready(physical::Backend::Gpu)) {
    context.gpu_admission.cancel(waiter);
    return;
  }
  const bool acquired = context.gpu_admission.try_acquire(waiter, [&] {
    auto available = context.gpu_available.load();
    while (available && !context.gpu_available.compare_exchange_weak(
                            available, available - 1)) {
    }
    return available != 0;
  });
  if (!acquired)
    return;
  auto submission = item->frame->schedule.issue_next(physical::Backend::Gpu);
  if (!submission) {
    context.release_gpu();
    return;
  }
  bind(item, *submission);
  const auto accepted = prepared->kernels[submission->task].submit(
      item->frame->invocations[item->lane].invocation, item->gpu_completion);
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (accepted.accepted == 0) {
      // Rejection owns no asynchronous work, so it can settle locally.
      if (item->done || item->timing_reported ||
          accepted.status.code == PS_KERNEL_OK_V8 || accepted.reserved)
        item->status = kernel_failure(ErrorCode::Internal,
                                      "invalid GPU submission rejection");
      else
        item->status = accepted.status;
      item->timing.completion_ns = elapsed();
      item->done = true;
    } else if (accepted.accepted != 1 || accepted.reserved ||
               accepted.status.code != PS_KERNEL_OK_V8) {
      // Acceptance may have transferred borrowing even on protocol failure.
      // Abort only after the backend supplies its terminal completion.
      item->completion_fault = true;
    }
  }
  record_issue(physical::Backend::Gpu, accepted.accepted == 0);
}
void RunState::invoke(void* pointer) noexcept {
  auto& item = *static_cast<Work*>(pointer);
  item.timing.cpu_start_ns = item.run->elapsed();
  bind_views(item);
  auto& lane = item.frame->invocations[item.lane];
  const auto& p = item.run->program();
  const auto& task = p.tasks[item.submission.task];
  if (task.kind != physical::TaskKind::Copy) {
    const auto initialization = item.run->prepared->initialization;
    if (initialization == HostOutputInitialization::Worker ||
        initialization == HostOutputInitialization::SmallTiles) {
      const auto& placement = p.placements[task.placement];
      for (const auto& output : lane.outputs) {
        if (worker_zeroes_output(initialization, task.kind, placement,
                                 static_cast<physical::Domain>(output.domain),
                                 output.bytes))
          std::memset(output.allocation, 0, output.bytes);
      }
    }
    const auto& kernel = item.run->prepared->kernels[item.submission.task];
    auto& inv = lane.invocation_v9;
    auto& run = *item.run;
    if (run.prepared->compact_work && run.work_credits &&
        run.cpu_cancellation.is_cancelled && kernel.uses_work_v9()) {
      // The entire CPU invocation, including its helper threads, completes
      // before this binding is restored and the worker's stack is released.
      plugin_internal::WorkCreditService credit{
          &run.work_credits->balance(item.lane),
          run.cpu_cancel_flags[0],
          run.cpu_cancel_flags[1],
          run.cpu_cancellation,
          {&item, consume_after_miss}};
      const auto ordinary = inv.work;
      inv.work = {&credit, plugin_internal::WorkCreditService::dispatch_v1};
      item.status = kernel.invoke(inv);
      inv.work = ordinary;
    } else {
      item.status = kernel.invoke(inv);
    }
    return;
  }
  const auto& input = lane.inputs[0];
  const auto& output = lane.outputs[0];
  const auto full_bytes = full_host_copy(p, task);
  if (full_bytes) {
    std::memcpy(
        output.allocation,
        static_cast<const std::uint8_t*>(input.allocation) + input.byte_offset,
        full_bytes);
    return;
  }
  const auto width =
      TensorSpan::element_size(p.layouts[task.reads[0].layout].element_type);
  if (input.layout->rank == 2 &&
      input.layout->strides[1] == static_cast<std::int64_t>(width) &&
      output.layout->strides[1] == static_cast<std::int64_t>(width) &&
      input.layout->strides[0] > 0 && output.layout->strides[0] > 0) {
    const auto* source =
        static_cast<const std::uint8_t*>(input.allocation) + input.byte_offset;
    auto* destination =
        static_cast<std::uint8_t*>(output.allocation) + output.byte_offset;
    const auto row_bytes = input.layout->shape[1] * width;
    for (std::uint64_t y = 0; y < input.layout->shape[0]; ++y)
      std::memcpy(destination + y * output.layout->strides[0],
                  source + y * input.layout->strides[0], row_bytes);
    return;
  }
  std::uint64_t count = 1;
  for (unsigned axis = 0; axis < input.layout->rank; ++axis)
    count *= input.layout->shape[axis];
  for (std::uint64_t sample = 0; sample < count; ++sample) {
    auto remainder = sample, offset = input.byte_offset,
         target = output.byte_offset;
    for (unsigned axis = input.layout->rank; axis-- > 0;) {
      auto coordinate = remainder % input.layout->shape[axis];
      remainder /= input.layout->shape[axis];
      target += coordinate * output.layout->strides[axis];
      auto stride = input.layout->strides[axis];
      if (stride < 0)
        offset -= coordinate * (static_cast<std::uint64_t>(-(stride + 1)) + 1);
      else
        offset += coordinate * static_cast<std::uint64_t>(stride);
    }
    std::memcpy(static_cast<std::uint8_t*>(output.allocation) + target,
                static_cast<const std::uint8_t*>(input.allocation) + offset,
                width);
  }
}
void RunState::complete(void* pointer) noexcept {
  auto& item = *static_cast<Work*>(pointer);
  auto* run = item.run;
  {
    std::lock_guard<std::mutex> lock(run->mutex);
    item.timing.completion_ns = run->elapsed();
    item.done = true;
    // The coordinator may release the last Run owner as soon as it observes
    // done. Finish every access to the Run before publishing this unlock.
    run->changed.notify_all();
  }
}

void RunState::record_issue(physical::Backend backend, bool rejected,
                            unsigned tasks) noexcept {
  auto& d = result.diagnostics;
  auto& b = d.backends[static_cast<unsigned>(backend)];
  b.submitted += tasks;
  ++b.inflight;
  b.rejected += rejected;
  b.peak_inflight = std::max(b.peak_inflight, b.inflight);
  d.submitted_tasks += tasks;
  d.peak_active_tasks = std::max(
      d.peak_active_tasks,
      static_cast<std::uint32_t>(d.submitted_tasks - d.completed_tasks));
}
void RunState::record_task(Work* item, ErrorCode code) noexcept {
  auto& timing = item->timing;
  timing.status = code;
  const auto& task = program().tasks[timing.task];
  if (timing.status == ErrorCode::Ok && task.kind == physical::TaskKind::Copy) {
    const auto& layout = program().layouts[task.reads[0].layout];
    std::uint64_t bytes = TensorSpan::element_size(layout.element_type);
    for (unsigned i = 0; i < layout.rank; ++i)
      bytes *= layout.shape[i];
    timing.copy_bytes = bytes;
  }
  auto& d = result.diagnostics;
  auto& b = d.backends[static_cast<unsigned>(timing.backend)];
  if (item->group_end)
    --b.inflight;
  ++b.completed;
  b.inflight_ns += timing.consumed_ns - timing.submit_ns;
  ++d.completed_tasks;
  d.ready_wait_ns += timing.submit_ns - timing.ready_ns;
  d.lane_wait_ns += timing.lane_wait_ns;
  d.context_wait_ns += timing.context_wait_ns;
  d.coordinator_delay_ns += timing.coordinator_delay_ns;
  d.completion_delay_ns += timing.consumed_ns - timing.completion_ns;
  d.copy_bytes += timing.copy_bytes;
  if (timing.backend == physical::Backend::Cpu) {
    d.cpu_queue_wait_ns += timing.cpu_start_ns - timing.submit_ns;
    const auto ended =
        item->cpu_end_ns ? item->cpu_end_ns : timing.completion_ns;
    d.cpu_invoke_ns += ended - timing.cpu_start_ns;
  }
  if (!options.trace_capacity)
    return;
  std::lock_guard<std::mutex> lock(diagnostics->mutex);
  if (diagnostics->task_count < diagnostics->tasks.size()) {
    diagnostics->tasks[diagnostics->task_count++] = timing;
    ++d.task_timing_count;
  } else {
    ++d.dropped_task_timings;
  }
}
void RunState::record_call(const CallRetirement& record) noexcept {
  if (!options.trace_capacity)
    return;
  const auto outcome =
      record.state == CallState::Succeeded ? CallOutcome::Succeeded
      : record.state == CallState::Failed  ? CallOutcome::Failed
                                           : CallOutcome::Elided;
  const ExecutionCallTiming timing{record.activation,  record.sequence,
                                   record.source_call, elapsed(),
                                   record.call,        outcome};
  std::lock_guard<std::mutex> lock(diagnostics->mutex);
  if (diagnostics->call_count < diagnostics->calls.size()) {
    diagnostics->calls[diagnostics->call_count++] = timing;
    ++result.diagnostics.call_timing_count;
  } else {
    ++result.diagnostics.dropped_call_timings;
  }
}

void RunState::deliver() {
  {
    std::lock_guard<std::mutex> lock(mutex);
    delivery_id = std::this_thread::get_id();
  }
  for (;;) {
    DeliveryRecord owned;
    auto& record = owned.record;
    {
      std::unique_lock<std::mutex> lock(mutex);
      changed.wait(lock, [&] {
        return record_count || delivery_stop || delivery_closed;
      });
      if (delivery_closed || (!record_count && delivery_stop))
        return;
      owned = std::move(*records[record_head]);
      records[record_head].reset();
      record_head = (record_head + 1) % records.size();
      --record_count;
    }
    bool failed = false;
    const auto started = elapsed();
    try {
      core_internal::CallbackEnvironment environment;
      options.on_call_retired(record);
    } catch (...) {
      failed = true;
    }
    observer_queue_wait.fetch_add(started - owned.queued_ns);
    observer_invoke.fetch_add(elapsed() - started);
    // Release the lane's owners before reporting settlement.
    const auto delivered_sequence = record.sequence;
    const auto delivered_call = record.source_call;
    owned = {};
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (failed) {
        delivery_closed = true;
        delivery_error = true;
        delivery_failed_sequence = delivered_sequence;
        delivery_failed_call = delivered_call;
        for (auto& pending : records)
          pending.reset();
        delivery_pending -= record_count;
        record_count = 0;
      } else {
        --delivery_pending;
      }
      observer_deliveries.fetch_add(1);
    }
    changed.notify_all();
    if (failed)
      return;
  }
}
void RunState::enqueue(DeliveryRecord record, bool last_record) {
  if (!options.on_call_retired)
    return;
  std::lock_guard<std::mutex> lock(mutex);
  if (delivery_closed)
    return;
  if (record_count == records.size())
    throw failure(ErrorCode::Internal, "retirement delivery capacity violated");
  record.queued_ns = elapsed();
  records[(record_head + record_count) % records.size()] = std::move(record);
  ++record_count;
  ++delivery_pending;
  if (last_record)
    delivery_stop = true;
  changed.notify_all();
}
void RunState::settle_delivery() {
  for (;;) {
    poll();
    std::unique_lock<std::mutex> lock(mutex);
    if (!delivery_pending)
      return;
    changed.wait_for(lock, std::chrono::milliseconds(2));
  }
}
Result<ResultRef> RunState::value(const Frame& frame, Id vi,
                                  const TileRequest* selection) {
  const auto& p = program();
  const auto& v = p.values[vi];
  const auto& identity = frame.identities[vi];
  if (!identity)
    return Result<ResultRef>(
        failure(ErrorCode::Internal, "missing dynamic value identity"));
  const bool canonical = complete_identity(p, *identity, vi, selection);
  if (canonical) {
    auto existing = identity->canonical.lock();
    if (existing.valid())
      return Result<ResultRef>(std::move(existing));
    if (!identity->reservation.id())
      return Result<ResultRef>(
          failure(ErrorCode::Internal, "expired canonical Result identity"));
  }
  auto made =
      canonical
          ? std::move(identity->reservation)
                .materialize(prepared->context->budget, *p.schemas[v.schema],
                             "physical-run", prepared->context->result_growth,
                             p.tile_extent)
          : ResultBuilder::start(
                prepared->context->budget, *p.schemas[v.schema], "physical-run",
                prepared->context->result_growth, p.tile_extent);
  if (!made.ok())
    return Result<ResultRef>(made.status());
  auto builder = made.take_value();
  const auto& directory = prepared->publications[vi];
  if (canonical && !directory.empty()) {
    ResourceVector<std::shared_ptr<const CpuStorage>> owners;
    owners.reserve(v.tiles.size());
    for (auto id : v.tiles)
      owners.push_back(frame.tiles[id].storage ? frame.tiles[id].storage
                                               : frame.memory.unpublished(id));
    auto sealed = data_internal::PreparedResultMember::bind_and_seal(
        std::move(builder), directory, std::move(owners));
    if (sealed.ok())
      identity->canonical = sealed.value().weak();
    return sealed;
  }
  for (auto id : v.tiles) {
    const auto& tile = p.tiles[id];
    if (selection) {
      auto member = selection->members.find(tile.member);
      if (member == selection->members.end() ||
          !member->second.contains(tile.tile_index))
        continue;
    }
    auto owner = frame.tiles[id];
    if (tile.domain == physical::Domain::Device && !owner.device)
      owner.device = frame.memory.unpublished_device(id);
    if (tile.domain != physical::Domain::Device && !owner.storage)
      owner = {frame.memory.unpublished(id), 0};
    if (!owner.storage && !owner.device)
      return Result<ResultRef>(
          failure(ErrorCode::Internal, "missing completed tile"));
    const auto& layout = p.layouts[tile.layout];
    TileView view(metadata, layout, true, owner.offset);
    Status published;
    const auto& spec = p.schemas[v.schema]->tensors[tile.member];
    if (owner.device) {
      published = data_internal::ResultDeviceAccess::publish(
          builder, tile.member, view.region, view.layout, owner.device);
    } else if (spec.layout.spatial && tile.domain != physical::Domain::Device &&
               !(v.kind == physical::ValueKind::Input &&
                 v.input_layout == physical::InputLayout::DenseHost) &&
               !owner.offset && owner.storage->bytes().size() == tile.bytes) {
      published = builder.publish_planar_tile(tile.member, view.region,
                                              p.tile_extent, owner.storage);
    } else {
      published = builder.publish_tensor(tile.member, view.region, view.layout,
                                         owner.storage);
    }
    if (!published.ok())
      return Result<ResultRef>(published);
  }
  auto sealed = builder.seal();
  if (sealed.ok() && canonical)
    identity->canonical = sealed.value().weak();
  return sealed;
}
const Status& RunState::execute_block(Frame* frame) {
  const auto& p = program();
  frame->update_head_wait();
  for (;;) {
    frame->schedule.waiting(physical::Backend::Cpu, AdmissionWait::Coordinator);
    frame->schedule.waiting(physical::Backend::Gpu, AdmissionWait::Coordinator);
    auto stopped = poll();
    if (stopped != ErrorCode::Ok)
      frame->abort(abort_status);
    // A lane publishes its entire issued prefix under one lock. Unused
    // records in a short packet cannot produce an independent event.
    for (std::size_t lane = 0; lane < frame->work.size(); lane += cpu_group) {
      auto& head = frame->work[lane];
      bool done, fault;
      {
        std::lock_guard<std::mutex> lock(mutex);
        done = head.busy && head.done;
        fault = head.busy && head.completion_fault;
      }
      if (fault)
        frame->abort(
            Status{ErrorCode::Internal, {}, FailureReason::MalformedEnvelope});
      if (!done)
        continue;
      const auto count = head.group_size;
      if (prepared->adaptive_group) {
        // Start with one task. The observed packet span includes time yielded
        // to other Runs, so contention also reduces subsequent packet sizes.
        const std::uint64_t target_ns =
            prepared->throughput_group ? 96000 : 32000;
        const auto& last = frame->work[lane + count - 1];
        const auto end =
            last.cpu_end_ns ? last.cpu_end_ns : last.timing.completion_ns;
        const auto duration = std::max<std::uint64_t>(
            1, (end - head.timing.cpu_start_ns) / count);
        issue_group = static_cast<std::uint32_t>(
            std::clamp<std::uint64_t>(target_ns / duration, 1, cpu_group));
      }
      for (unsigned i = 0; i < count; ++i) {
        auto& item = frame->work[lane + i];
        item.timing.consumed_ns = elapsed();
        auto& status = frame->completion;
        assign_kernel_status(&status, item.status);
        const auto task = item.submission.task;
        if (item.root_rejected) {
          {
            std::lock_guard<std::mutex> work_lock(work_mutex);
            copy_status(&status, root_work_failure);
          }
          frame->abort(status);
        } else if (!status.ok()) {
          status.detail.origin = FailureOrigin::Backend;
          status.detail.scope = FailureScope::Run;
          auto ci = p.tasks[task].call;
          status.detail.node_id =
              ci == physical::none ? 0 : p.calls[ci].source_call;
          status.detail.task_id = task;
          if (p.placements[p.tasks[task].placement].backend ==
                  physical::Backend::Gpu &&
              status.code == ErrorCode::BackendUnavailable)
            frame->abort(status);
        }
        if (status.ok()) {
          for (auto id : p.tasks[task].writes) {
            if (frame->holds[id]) {
              if (p.tiles[id].domain == physical::Domain::Device)
                frame->tiles[id] = {frame->memory.publish_device(id), 0};
              else if (auto* data = frame->memory.private_tile(id))
                frame->tiles[id].host_data = data;
              else
                frame->tiles[id] = {frame->memory.publish(id), 0};
            } else {
              frame->memory.discard(id);
            }
          }
        } else {
          for (auto id : p.tasks[task].writes)
            frame->memory.discard(id);
        }
        frame->release_readers(task);
        frame->schedule.complete(item.submission.key, status);
        record_task(&item, status.code);
        item.busy = false;
        if (item.lane >= lanes)
          prepared->context->release_gpu();
      }
    }
    while (frame->skipped < frame->schedule.skipped_count()) {
      auto task = frame->schedule.skipped_task(frame->skipped++);
      frame->release_readers(task);
      for (auto id : p.tasks[task].writes)
        frame->memory.discard(id);
    }
    frame->update_head_wait();
    while (auto retired = frame->schedule.retire_next()) {
      frame->update_head_wait();
      for (auto vi : p.calls[retired->call].returns)
        for (auto id : p.values[vi].tiles)
          frame->release_tile(id);
      record_call(*retired);
      if (options.on_call_retired) {
        DeliveryRecord owned =
            std::move(frame->exports[p.calls[retired->call].ordinal]);
        auto& record = owned.record;
        record.sequence = retired->sequence;
        record.activation = retired->activation;
        record.source_call = retired->source_call;
        record.call = retired->call;
        record.failed_task = retired->failed_task;
        record.outcome =
            retired->state == CallState::Succeeded ? CallOutcome::Succeeded
            : retired->state == CallState::Failed  ? CallOutcome::Failed
                                                   : CallOutcome::Elided;
        if (record.outcome == CallOutcome::Failed)
          copy_status(&record.status, frame->schedule.retirement_failure());
        if (record.outcome != CallOutcome::Succeeded)
          record.values.clear();
        // Coordinator-eligible chains have one terminal block. The observer
        // can exit after this record even if boundary COPYs still need to
        // drain.
        const bool last_record =
            prepared->inline_cpu != InlineCpu::Off &&
            retired->call == p.blocks[frame->block].calls.back();
        enqueue(std::move(owned), last_record);
      }
      ++result.diagnostics.retired_calls;
    }
    if (frame->schedule.drained()) {
      prepared->context->cpu_admission.cancel(frame->cpu_waiter);
      prepared->context->gpu_admission.cancel(frame->gpu_waiter);
      frame->finish_drain();
      submission = frame->schedule.next_submission();
      sequence = frame->schedule.next_sequence();
      publish_diagnostics();
      frame->schedule.copy_settled_status(&block_status);
      return block_status;
    }
    if (poll() != ErrorCode::Ok)
      frame->abort(abort_status);
    bool settled_locally = false;
    for (std::size_t i = 0; i < frame->work.size(); i += cpu_group) {
      auto& item = frame->work[i];
      // Match cancellation's bounded safe-point admission: a rejection racing
      // issue may leave already-accepted work, but the next lane is gated.
      if (work_rejected.load(std::memory_order_acquire))
        break;
      if (item.busy)
        continue;
      if (item.lane >= lanes) {
        submit_gpu(&item);
        continue;
      }
      auto& context = *prepared->context;
      const auto next = frame->schedule.next_ready(physical::Backend::Cpu);
      if (next == physical::none) {
        context.cpu_admission.cancel(frame->cpu_waiter);
        continue;
      }
      if (!frame->cached.empty() && frame->cached[next]) {
        auto hit = frame->schedule.issue_next(physical::Backend::Cpu);
        frame->release_readers(next);
        frame->schedule.complete(hit->key, Status::success());
        settled_locally = true;
        break;
      }
      if (!frame->shared_bound && !frame->shared_views.empty() &&
          prepared->shared_reads.contains(next))
        frame->bind_shared_reads();
      auto status = CpuSubmission::Busy;
      CpuWork inline_work;
      const bool offer_inline =
          prepared->inline_cpu != InlineCpu::Off &&
          can_inline(prepared->plan, next, prepared->inline_cpu);
      context.cpu_admission.try_acquire(frame->cpu_waiter, [&] {
        status = context.workers.submit_ready(
            &item, acquire, offer_inline ? &inline_work : nullptr);
        return status == CpuSubmission::Accepted;
      });
      if (status == CpuSubmission::Accepted) {
        record_issue(physical::Backend::Cpu, false, item.group_size);
        if (inline_work.invoke) {
          publish_diagnostics();
          context.workers.execute_inline(inline_work);
          settled_locally = true;
          break;
        }
      } else if (status == CpuSubmission::Closed) {
        frame->abort(failure(ErrorCode::Cancelled, "context stopped"));
      }
    }
    if (settled_locally)
      continue;
    frame->update_head_wait();
    for (unsigned backend = 0; backend < 2; ++backend) {
      const auto kind = static_cast<physical::Backend>(backend);
      const bool ready = frame->schedule.has_ready(kind);
      bool free_lane = false;
      const auto begin = backend ? lanes : 0;
      const auto end = backend ? lanes + gpu_lanes : lanes;
      for (auto lane = begin; lane < end; ++lane)
        free_lane |= !frame->work[lane * cpu_group].busy;
      frame->schedule.waiting(kind, !ready      ? AdmissionWait::Coordinator
                                    : free_lane ? AdmissionWait::Context
                                                : AdmissionWait::Lane);
    }
    if (frame->schedule.drained())
      continue;
    if (!frame->schedule.inflight() &&
        !frame->schedule.has_ready(physical::Backend::Cpu) &&
        !frame->schedule.has_ready(physical::Backend::Gpu)) {
      frame->abort(
          failure(ErrorCode::Internal, "admitted block cannot progress"));
      continue;
    }
    publish_diagnostics();
    std::unique_lock<std::mutex> lock(mutex);
    const auto event = [&] {
      if (admission_changed)
        return true;
      if (!frame->schedule.aborted() &&
          (delivery_error || cancellation.cancelled() ||
           stop_token.cancelled() ||
           work_rejected.load(std::memory_order_acquire)))
        return true;
      // CPU packet members complete together. Each GPU credit has one slot.
      const bool check_fault = !frame->schedule.aborted();
      for (std::size_t i = 0; i < frame->work.size(); i += cpu_group) {
        const auto& head = frame->work[i];
        if (head.busy && (head.done || (check_fault && head.completion_fault)))
          return true;
      }
      return false;
    };
    if (!event()) {
      ++result.diagnostics.coordinator_waits;
      changed.wait_for(lock, std::chrono::milliseconds(2), event);
      ++result.diagnostics.coordinator_wakeups;
    }
    admission_changed = false;
  }
}
void RunState::run(ObserverWorker& observer) noexcept {
  prepared->context->executing_runs.fetch_add(1, std::memory_order_relaxed);
  ResourceVector<std::pair<TileKey, TileCache::Owner>> pending_tiles;
  core_internal::ResourceMetadataScope observation(
      prepared->context->budget, diagnostics->metadata_observation);
  try {
    if (options.on_call_retired)
      observer.submit(this);
    auto incoming = std::move(initial);
    auto block = program().entry;
    const auto cpu_limit = lanes;
    const auto gpu_limit = gpu_lanes;
    for (;;) {
      if (poll() != ErrorCode::Ok)
        break;
      if (activation == options.maximum_block_activations ||
          activation == UINT64_MAX - 1) {
        observe(failure(ErrorCode::ResourceExhausted, "Run activation limit"));
        break;
      }
      ++activation;
      ++result.diagnostics.activations;
      const auto& b = program().blocks[block];
      const auto& requirements = prepared->blocks[block];
      lanes = std::min(cpu_limit, requirements.lanes[0]);
      gpu_lanes = std::min(gpu_limit, requirements.lanes[1]);
      if (!charge(requirements.work))
        break;
      auto frame = [&]() {
        ResourceAdmissionFailure capacity;
        bool rejected = false;
        core_internal::ResourceAdmissionScope admission(
            prepared->context->budget, &capacity, &rejected);
        try {
          return Frame(*this, block, std::move(incoming));
        } catch (...) {
          ErrorCode code = ErrorCode::OperationFailed;
          try {
            throw;
          } catch (const Status& status) {
            code = status.code;
          } catch (const std::bad_alloc&) {
            code = ErrorCode::ResourceExhausted;
          } catch (...) {
          }
          ++result.diagnostics.block_admission_failures;
          if (!result.diagnostics.last_block_admission_failure ||
              result.diagnostics.last_block_admission_failure->activation !=
                  activation)
            result.diagnostics.last_block_admission_failure =
                BlockAdmissionFailure{block, activation, code, {}};
          if (rejected)
            result.diagnostics.last_block_admission_failure->capacity =
                capacity;
          throw;
        }
      }();
      const auto& status = execute_block(&frame);
      if (frame.schedule.aborted() && !status.ok())
        observe(status);
      // A task failure is the terminal candidate only after delivery settles.
      // Observer/context/device aborts outrank it even when the failed call's
      // own retirement callback is the callback that throws.
      settle_delivery();
      if (poll() != ErrorCode::Ok)
        break;
      if (!status.ok()) {
        observe(status);
        break;
      }
      const auto condition = [](void* context, Id tile) {
        auto& current = *static_cast<Frame*>(context);
        const auto& p = current.run.program();
        return current.tiles[tile]
                   .host_data[p.layouts[p.tiles[tile].layout].byte_offset] != 0;
      };
      Id choice = 0;
      if (prepared->code)
        choice = prepared->code->transition(block, &frame, condition);
      else if (b.end == physical::EndKind::Return)
        choice = physical::none;
      else if (b.end == physical::EndKind::Branch)
        choice =
            condition(&frame, program().values[b.condition].tiles[0]) ? 0 : 1;
      if (choice == physical::none) {
        result.results = std::move(frame.final_results);
        pending_tiles = std::move(frame.candidates);
        break;
      }
      const auto& edge = b.edges[choice];
      incoming =
          Incoming(metadata, program().tiles.size(), program().values.size());
      for (auto vi : edge.live_values) {
        incoming.identities[vi] = frame.identities[vi];
        incoming.canonical[vi] = frame.canonical[vi];
        for (auto tile : program().values[vi].tiles)
          incoming.tiles[tile] = frame.tiles[tile];
      }
      for (std::size_t i = 0; i < edge.arguments.size(); ++i) {
        const auto& source = program().values[edge.arguments[i]];
        const auto target_id = program().blocks[edge.target].arguments[i];
        const auto& target = program().values[target_id];
        incoming.identities[target_id] = frame.identities[edge.arguments[i]];
        if (complete_identity(program(), *incoming.identities[target_id],
                              target_id))
          incoming.canonical[target_id] = frame.canonical[edge.arguments[i]];
        std::size_t cursor = 0;
        for (auto tile : target.tiles) {
          const auto& to = program().tiles[tile];
          while (program().tiles[source.tiles[cursor]].member != to.member ||
                 program().tiles[source.tiles[cursor]].tile_index !=
                     to.tile_index)
            ++cursor;
          incoming.tiles[tile] = frame.tiles[source.tiles[cursor]];
        }
      }
      block = edge.target;
    }
  } catch (const Status& status) {
    observe(status);
  } catch (const std::bad_alloc&) {
    observe({ErrorCode::ResourceExhausted, {}});
  } catch (...) {
    observe({ErrorCode::OperationFailed, {}});
  }
  // The frame destructor has drained all accepted invocations before here.
  prepared->context->executing_runs.fetch_sub(1, std::memory_order_relaxed);
  settle_delivery();
  {
    std::lock_guard<std::mutex> lock(mutex);
    delivery_stop = true;
    changed.notify_all();
  }
  if (options.on_call_retired)
    observer.wait_idle();
  initial = {};
  input_identities.clear();
  records.clear();
  options.on_call_retired = {};
  if (work_credits) {
    std::lock_guard<std::mutex> work_lock(work_mutex);
    fold_work_locked();
    work_credits.reset();
  }
  if (frame_metadata) {
    metadata.shrink(ResourceCapacity::host(frame_metadata, frame_metadata));
    frame_metadata = 0;
  }
  poll();
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (cancellation.cancelled() || stop_token.cancelled())
      observe({ErrorCode::Cancelled, {}});
    else if (!prepared->plan.current())
      observe({ErrorCode::Stale, {}});
    if (!abort_status.ok()) {
      result.results.clear();
    } else {
      for (const auto& entry : pending_tiles) {
        try {
          prepared->context->tile_cache.store(entry.first, entry.second);
        } catch (const std::bad_alloc&) {
          break;
        }
      }
    }
    publish_diagnostics();
    terminal = true;
  }
  terminal_changed.notify_all();
}
void ObserverWorker::close() noexcept {
  if (!thread_.joinable())
    return;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stopping_ = true;
  }
  changed_.notify_one();
  thread_.join();
}

void ObserverWorker::submit(RunState* run) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!thread_.joinable())
    thread_ = std::thread([this] { serve(); });
  job_ = run;
  changed_.notify_one();
}

void ObserverWorker::wait_idle() {
  std::unique_lock<std::mutex> lock(mutex_);
  changed_.wait(lock, [this] { return !job_; });
}

void ObserverWorker::serve() {
  for (;;) {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [this] { return job_ || stopping_; });
    if (stopping_) {
      // The coordinator joins this worker during thread exit. Reentrant TLS
      // destructors must not try to join that coordinator or its peers.
      executor_sdk::mark_coordinator_thread();
      return;
    }
    auto* run = job_;
    lock.unlock();
    run->deliver();
    lock.lock();
    job_ = nullptr;
    changed_.notify_one();
  }
}

void CoordinatorSlot::serve(bool once) noexcept {
  ObserverWorker observer;
  executor_sdk::mark_coordinator_thread();
  for (;;) {
    std::shared_ptr<RunState> current;
    {
      std::unique_lock<std::mutex> lock(mutex);
      changed.wait(lock, [&] { return job || stopping; });
      if (!job)
        return;
      current = std::move(job);
    }
    current->run(observer);
    // A temporary slot is reapable only after its observer TLS has exited.
    if (once)
      observer.close();
    // Provider destruction may release this or another public Context. Such
    // shutdown stops and detaches coordinators; each thread still owns its
    // slot.
    current.reset();
    {
      std::lock_guard<std::mutex> lock(mutex);
      busy = false;
    }
    if (once)
      return;
  }
}
}  // namespace ps::execution_internal

namespace ps {
namespace {
using execution_internal::ContextState;
using execution_internal::CoordinatorSlot;
using execution_internal::PreparedState;
using execution_internal::RunState;
Status stale() {
  return {ErrorCode::Stale, "invalid, stale or foreign plan"};
}
Result<execution_internal::Incoming> bind_inputs(
    const PreparedState& prepared, const ExecutionBindings& bindings,
    const ResourceLease& metadata, executor_sdk::CheckedHostBindings* checked) {
  using Answer = Result<execution_internal::Incoming>;
  const auto& plan = prepared.plan;
  const auto& p = plan.program();
  if (bindings.inputs.size() != plan.input_declarations().size())
    return Answer({ErrorCode::InvalidArgument, "binding count mismatch"});
  if (checked && checked->program == &p && checked->bindings == &bindings) {
    execution_internal::Incoming result(metadata, p.tiles.size(),
                                        p.values.size());
    for (std::size_t i = 0; i < p.inputs.size(); ++i) {
      const auto id = p.inputs[i];
      const auto& value = checked->values[i];
      const auto& source = bindings.inputs[value.binding_index].result;
      auto snapshot = source.capture();
      if (!snapshot.ok())
        return Answer(snapshot.status());
      auto identity = execution_internal::make_identity(
          prepared.context->budget, id, &snapshot.value());
      if (!identity.ok())
        return Answer(identity.status());
      result.identities[id] = identity.take_value();
      result.identities[id]->canonical_allowed = value.whole;
      if (value.whole)
        result.canonical[id] = snapshot.value();
      for (auto tile : p.values[id].tiles) {
        const auto& t = p.tiles[tile];
        auto storage =
            execution_internal::ResultWindowAccess::indexed_host_storage(
                source, t.member, t.tile_index);
        auto work =
            execution_internal::ResultWindowAccess::charge_binding_lookup(
                source, p.layouts[p.tiles[tile].layout].rank);
        if (!work.ok())
          return Answer(work);
        auto retained = prepared.context->budget.reference(std::move(storage));
        if (!retained.ok())
          return Answer(retained.status());
        result.tiles[tile] = {retained.take_value(), 0};
      }
    }
    return Answer(std::move(result));
  }
  bool indexed_inputs = checked != nullptr;
  ResourceVector<const ExecutionBinding*> named{
      ResourceAllocator<const ExecutionBinding*>(prepared.context->budget)};
  named.reserve(bindings.inputs.size());
  for (const auto& input : bindings.inputs) {
    if (!input.result.valid())
      return Answer({ErrorCode::InvalidArgument, "invalid binding"});
    named.push_back(&input);
  }
  std::sort(named.begin(), named.end(),
            [](const auto* a, const auto* b) { return a->name < b->name; });
  if (std::adjacent_find(named.begin(), named.end(),
                         [](const auto* a, const auto* b) {
                           return a->name == b->name;
                         }) != named.end())
    return Answer({ErrorCode::InvalidArgument, "duplicate binding"});
  execution_internal::Incoming result(metadata, p.tiles.size(),
                                      p.values.size());
  ResourceVector<const void*> allocations{
      ResourceAllocator<const void*>(prepared.context->budget)};
  bool have_regions = !prepared.range_first_task;
  std::size_t region_index = 0;
  for (std::size_t input = 0; input < plan.input_declarations().size();
       ++input) {
    const auto& declaration = plan.input_declarations()[input];
    auto found =
        std::lower_bound(named.begin(), named.end(), declaration.name,
                         [](const auto* binding, const std::string& name) {
                           return binding->name < name;
                         });
    if (found == named.end() || (*found)->name != declaration.name)
      return Answer({ErrorCode::InvalidArgument, "missing input binding"});
    if (!(*found)->result.schema().same_schema(*declaration.result_schema))
      return Answer({ErrorCode::TypeMismatch, "input schema mismatch"});
    auto snapshot = (*found)->result.capture();
    if (!snapshot.ok())
      return Answer(snapshot.status());
    auto descriptor = snapshot.value().descriptor();
    if (!descriptor.ok())
      return Answer(descriptor.status());
    const auto value_id = p.inputs[input];
    auto made_identity = execution_internal::make_identity(
        prepared.context->budget, value_id, &snapshot.value());
    if (!made_identity.ok())
      return Answer(made_identity.status());
    auto identity = made_identity.take_value();
    using Window = execution_internal::ResultWindowAccess;
    std::array<Window::SealedMember, 16> directories{};
    if (checked) {
      indexed_inputs &= descriptor.value().sealed();
      for (unsigned m = 0; m < descriptor.value().tensor_count(); ++m)
        directories[m] =
            Window::sealed_member(snapshot.value(), descriptor.value(), m);
    }
    std::array<std::uint64_t, 16> counts{};
    for (auto id : p.values[value_id].tiles) {
      const auto& tile = p.tiles[id];
      const auto& layout = p.layouts[tile.layout];
      const TensorSpan* indexed_span = directories[tile.member].match(
          tile.tile_index, plan.input_tile_grids()[input][tile.member]);
      if (!indexed_span && !have_regions) {
        prepared.ensure_input_regions();
        have_regions = true;
      }
      const auto& region = indexed_span ? indexed_span->region()
                                        : prepared.input_regions[region_index];
      ++region_index;
      if (tile.domain == physical::Domain::Device) {
        auto view = data_internal::ResultDeviceAccess::acquire(
            snapshot.value(), descriptor.value(), tile.member, region);
        if (!view.ok())
          return Answer(view.status());
        if (!prepared.native ||
            !prepared.native->device->owns(*view.value().storage()))
          return Answer({ErrorCode::TypeMismatch,
                         "Device binding belongs to a different device"});
        for (unsigned axis = 0; axis < layout.rank; ++axis)
          if (layout.shape[axis] > 1 &&
              view.value().layout().byte_strides[axis] != layout.strides[axis])
            return Answer({ErrorCode::TypeMismatch,
                           "Device input layout requires an explicit COPY"});
        auto offset =
            view.value().byte_address(layout.origin.data(), layout.rank);
        if (!offset.ok())
          return Answer(offset.status());
        if (offset.value() < layout.byte_offset)
          return Answer({ErrorCode::TypeMismatch,
                         "Device origin cannot bind compiled view"});
        const auto base = offset.value() - layout.byte_offset;
        const auto size = view.value().storage()->size();
        if (base > size || tile.bytes > size - base || base % tile.alignment)
          return Answer(
              {ErrorCode::TypeMismatch, "Device allocation contract mismatch"});
        auto owner = data_internal::ResultDeviceAccess::reference(
            prepared.context->budget, view.value().storage());
        if (!owner.ok())
          return Answer(owner.status());
        if (p.values[value_id].input_layout ==
            physical::InputLayout::DirectTiles)
          allocations.push_back(view.value().storage().get());
        result.tiles[id] = {owner.take_value(), base};
      } else {
        bool indexed = indexed_span != nullptr;
        TensorSpan acquired;
        const TensorSpan* view = indexed_span;
        if (view) {
          auto work =
              Window::charge_binding_lookup(snapshot.value(), layout.rank);
          if (!work.ok())
            return Answer(work);
        } else {
          auto span = Window::binding_span(snapshot.value(), descriptor.value(),
                                           tile.member, tile.tile_index, region,
                                           checked ? &indexed : nullptr);
          if (!span.ok())
            return Answer(span.status());
          acquired = span.take_value();
          view = &acquired;
        }
        if (tile.domain == physical::Domain::Shared &&
            (!prepared.native ||
             !prepared.native->device->owns(*view->storage())))
          return Answer({ErrorCode::TypeMismatch,
                         "Shared binding belongs to a different device"});
        for (unsigned axis = 0; axis < layout.rank; ++axis)
          if (layout.shape[axis] > 1 &&
              view->layout().byte_strides[axis] != layout.strides[axis])
            return Answer({ErrorCode::TypeMismatch,
                           "input layout requires an explicit COPY"});
        auto offset = view->byte_address(layout.origin.data(), layout.rank);
        if (!offset.ok())
          return Answer(offset.status());
        if (offset.value() < layout.byte_offset)
          return Answer({ErrorCode::TypeMismatch,
                         "input origin cannot bind compiled view"});
        auto base = offset.value() - layout.byte_offset;
        indexed_inputs &= indexed && base == 0;
        const auto bytes = view->storage()->bytes();
        const auto alignment =
            tile.domain != physical::Domain::Device &&
                    p.values[value_id].input_layout ==
                        physical::InputLayout::DirectTiles
                ? std::max<std::uint64_t>(tile.alignment, host_page_alignment())
                : tile.alignment;
        if (base > bytes.size() || tile.bytes > bytes.size() - base ||
            reinterpret_cast<std::uintptr_t>(bytes.data() + base) % alignment)
          return Answer(
              {ErrorCode::TypeMismatch, "input allocation contract mismatch"});
        auto owner = prepared.context->budget.reference(view->storage());
        if (!owner.ok())
          return Answer(owner.status());
        if (p.values[p.inputs[input]].input_layout ==
            physical::InputLayout::DirectTiles)
          allocations.push_back(view->storage().get());
        result.tiles[id] = {owner.take_value(), base};
      }
      auto samples = region.element_count();
      if (!samples.ok() ||
          !core_internal::checked_add(counts[tile.member], samples.value(),
                                      &counts[tile.member]))
        identity->canonical_allowed = false;
    }
    // Every selected tile was proved to be inside the captured coverage.
    // Disjoint equal cardinality therefore proves exact full coverage without
    // enumerating or retaining the source's potentially huge tile directory.
    for (unsigned member = 0; member < descriptor.value().tensor_count();
         ++member) {
      auto actual = descriptor.value().tensor_coverage(member).element_count();
      if (!actual.ok() || counts[member] != actual.value())
        identity->canonical_allowed = false;
    }
    if (checked)
      checked->values[input] = {
          static_cast<std::size_t>(*found - bindings.inputs.data()),
          identity->canonical_allowed};
    if (identity->canonical_allowed)
      result.canonical[value_id] = snapshot.value();
    result.identities[value_id] = std::move(identity);
  }
  std::sort(allocations.begin(), allocations.end(), std::less<const void*>{});
  if (std::adjacent_find(allocations.begin(), allocations.end()) !=
      allocations.end())
    return Answer({ErrorCode::TypeMismatch,
                   "shared input backing requires an explicit COPY"});
  if (indexed_inputs) {
    checked->program = &p;
    checked->bindings = &bindings;
  }
  return Answer(std::move(result));
}
}  // namespace

PhysicalExecutionContext::PhysicalExecutionContext(
    std::shared_ptr<OperationRegistry> operations,
    ExecutionContextConfig config, ResourceBudget budget) {
  if (!operations || !operations->frozen() || !config.maximum_queued_tasks ||
      !config.maximum_runs || config.maximum_runs > 65536 ||
      config.cpu_workers > 4096 || config.maximum_gpu_submissions > 4096 ||
      !config.maximum_live_bytes)
    throw std::invalid_argument("invalid execution context configuration");
  auto count = config.cpu_workers;
  if (!count)
    count = std::max(1U, std::min(32U, std::thread::hardware_concurrency()));
  state_ = std::make_shared<ContextState>(std::move(operations), count, config,
                                          std::move(budget));
}
PhysicalExecutionContext::~PhysicalExecutionContext() noexcept {
  std::vector<std::weak_ptr<RunState>> runs;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->closed = true;
    runs.swap(state_->runs);
  }
  for (const auto& weak : runs)
    if (auto run = weak.lock())
      run->cancel();
  for (const auto& weak : runs)
    if (auto run = weak.lock()) {
      std::unique_lock<std::mutex> lock(run->mutex);
      run->terminal_changed.wait(lock, [&] { return run->terminal; });
    }
  state_->workers.shutdown();
  state_->shutdown_coordinators();
  const auto directory_bytes = runs.capacity() * sizeof(runs[0]);
  std::vector<std::weak_ptr<RunState>>().swap(runs);
  core_internal::ResourceMetadataAccess::withdraw(state_->metadata,
                                                  directory_bytes);
}
Result<PhysicalPreparedPlan> PhysicalExecutionContext::prepare(
    const ExecutionPlan& plan) const {
  using Answer = Result<PhysicalPreparedPlan>;
  if (!plan.current() || !plan.bound_to(*state_->registry))
    return Answer(stale());
  std::shared_ptr<CoordinatorSlot> retired;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->closed)
      return Answer({ErrorCode::Cancelled, "context stopped"});
    retired = state_->take_idle_coordinators();
  }
  CoordinatorSlot::join_all(std::move(retired));
  try {
    const auto& p = plan.program();
    std::uint64_t bytes = sizeof(PreparedState) + 64;
    auto count = [&](std::size_t size, std::size_t width) {
      if (!core_internal::checked_multiply_add(size, width, bytes, &bytes))
        throw std::bad_alloc();
    };
    std::size_t input_tiles = 0;
    for (auto value : p.inputs) {
      input_tiles += p.values[value].tiles.size();
      for (auto tile : p.values[value].tiles)
        count(p.layouts[p.tiles[tile].layout].rank, sizeof(RegionDimension));
    }
    count(input_tiles, sizeof(Region));
    const auto bindings =
        execution_internal::host_binding_range(plan, state_->cpu_count);
    const auto* range = bindings.first;
    if (!range)
      count(p.layouts.size(), sizeof(ps_kernel_layout_v8));
    count(p.tasks.size(),
          sizeof(PreparedKernel) +
              (range ? 0 : sizeof(execution_internal::TaskBindingOffsets)));
    count(p.blocks.size(), sizeof(execution_internal::BlockRequirements));
    const auto shared = range || &p == execution_internal::compiled_program
                            ? execution_internal::SharedReads{}
                            : execution_internal::shared_host_reads(p);
    std::uint64_t binding_count = 0;
    if (!range) {
      for (physical::Id id = 0; id < p.tasks.size(); ++id) {
        const auto& task = p.tasks[id];
        const auto reads =
            shared.contains(id) && id != shared.first ? 0 : task.reads.size();
        if (!core_internal::checked_add(binding_count, reads, &binding_count) ||
            !core_internal::checked_add(binding_count, task.writes.size(),
                                        &binding_count))
          throw std::bad_alloc();
      }
      if (binding_count > std::vector<physical::Id>().max_size())
        throw std::bad_alloc();
      count(binding_count, sizeof(physical::Id));
    }
    auto metadata =
        state_->budget.reserve(ResourceCapacity::host(bytes, bytes));
    if (!metadata.ok())
      return Answer(metadata.status());
    auto prepared = std::make_shared<PreparedState>();
    prepared->metadata = metadata.take_value();
    core_internal::ResourceMetadataAccess::commit(prepared->metadata,
                                                  sizeof(PreparedState));
    prepared->context = state_;
    prepared->plan = plan;
    if (&p == execution_internal::compiled_program) {
      if (std::strcmp(execution_internal::compiled_code->runtime_identity,
                      PHOTOSPIDER_CACHE_BUILD_ID) != 0)
        return Answer(
            {ErrorCode::Stale, "compiled executor runtime identity changed"});
      prepared->code = execution_internal::compiled_code;
      execution_internal::compiled_program = nullptr;
    }
    prepared->shared_reads = shared;
#if (defined(__APPLE__) && defined(__aarch64__)) || \
    (defined(__linux__) && defined(__x86_64__))
    if (p.tasks.size() == 1) {
      const auto& task = p.tasks.front();
      const auto& placement = p.placements[task.placement];
      constexpr std::uint64_t mib = UINT64_C(1024) * 1024;
#if defined(__linux__)
      // Larger Linux mappings already receive transparent huge-page advice.
      constexpr auto heap_limit = 32 * mib;
#else
      constexpr auto heap_limit = 128 * mib;
#endif
      prepared->private_host_scratch =
          task.kind == physical::TaskKind::Kernel &&
          task.call != physical::none &&
          placement.backend == physical::Backend::Cpu &&
          placement.domain == physical::Domain::Host &&
          p.kernels[task.kernel].abi_version == 9 && task.scratch[0] &&
          task.scratch[0] < heap_limit && !task.scratch[1] &&
          !task.scratch[2] &&
          plugin_internal::KernelPreparationWorkspace::initializes_host_scratch(
              *plan.calls()[task.call].prepared);
#if defined(__linux__)
      if (prepared->private_host_scratch) {
        const auto* setting =
            std::getenv("PHOTOSPIDER_PHYSICAL_LINUX_HEAP_SCRATCH");
        prepared->private_host_scratch = setting && !std::strcmp(setting, "1");
      }
#endif
    }
#endif
    prepared->range_first_task = range;
    prepared->linear_reader_range = bindings.linear_reads;
    prepared->input_tile_count = input_tiles;
    if (!range)
      prepared->ensure_input_regions();
    for (physical::Id block = 0; block < p.blocks.size(); ++block)
      prepared->schedule_bytes =
          std::max(prepared->schedule_bytes,
                   execution_internal::TaskSchedule::metadata_bytes(
                       p, block, range != nullptr));
    const auto* worker_zero = std::getenv("PHOTOSPIDER_PHYSICAL_WORKER_ZERO");
    const bool automatic_zero =
        !worker_zero || !std::strcmp(worker_zero, "auto");
    if (!automatic_zero) {
      if (std::strcmp(worker_zero, "1") == 0)
        prepared->initialization =
            execution_internal::HostOutputInitialization::Worker;
      else if (std::strcmp(worker_zero, "0") != 0)
        return Answer({ErrorCode::InvalidArgument,
                       "physical worker zero must be auto, 0 or 1"});
    }
    if (const char* option = std::getenv("PHOTOSPIDER_PHYSICAL_FAST_CANCEL")) {
      if (!std::strcmp(option, "0"))
        prepared->fast_cpu_cancel = false;
      else if (std::strcmp(option, "1"))
        return Answer({ErrorCode::InvalidArgument,
                       "physical fast cancellation must be 0 or 1"});
    }
    // Only the coordinator releases successors. Tasks ready at the same
    // acquisition cannot depend on each other. A packet stops at the next
    // call so it never mixes retirement or fault attribution across calls.
    const auto* ready_setting = std::getenv("PHOTOSPIDER_PHYSICAL_GROUP_READY");
    if (ready_setting && std::strcmp(ready_setting, "0") &&
        std::strcmp(ready_setting, "1"))
      return Answer({ErrorCode::InvalidArgument,
                     "physical ready grouping must be 0 or 1"});
    const bool group_ready =
        (!ready_setting || !std::strcmp(ready_setting, "1")) &&
        std::all_of(p.tiles.begin(), p.tiles.end(),
                    [](const auto& tile) {
                      return tile.domain == physical::Domain::Host;
                    }) &&
        std::none_of(p.tasks.begin(), p.tasks.end(), [](const auto& task) {
          return task.scratch[1] || task.scratch[2];
        });
    const bool can_group =
        p.blocks.size() == 1 &&
        p.blocks.front().end == physical::EndKind::Return &&
        !state_->tile_cache.limit() && (group_ready || p.calls.size() == 1) &&
        std::all_of(plan.calls().begin(), plan.calls().end(),
                    [](const auto& c) {
                      return c.prepared->traits().side_effect_free;
                    }) &&
        std::all_of(p.tasks.begin(), p.tasks.end(), [&](const auto& t) {
          const auto& placement = p.placements[t.placement];
          const bool host_work =
              t.kind == physical::TaskKind::Kernel ||
              (t.kind == physical::TaskKind::Copy &&
               p.tiles[t.reads.front().tile].domain == physical::Domain::Host &&
               p.tiles[t.writes.front()].domain == physical::Domain::Host);
          return t.call != physical::none && host_work &&
                 (group_ready || t.predecessors.empty()) &&
                 placement.backend == physical::Backend::Cpu &&
                 placement.domain == physical::Domain::Host;
        });
    if (can_group) {
      for (const auto& call : p.calls)
        prepared->max_tasks_in_call =
            std::max(prepared->max_tasks_in_call,
                     static_cast<std::uint32_t>(call.tasks.size()));
      const char* option = std::getenv("PHOTOSPIDER_PHYSICAL_CPU_GROUP");
      // Keep small ready waves spread across available lanes. Larger calls
      // amortize a queue handoff across up to eight already-ready tasks.
      prepared->cpu_group =
          !option && prepared->max_tasks_in_call / state_->cpu_count >= 32 ? 8
                                                                           : 2;
      prepared->balance_ready = !option;
      const bool throughput = option && !std::strcmp(option, "throughput");
      if (throughput || (option && !std::strcmp(option, "adaptive"))) {
        prepared->adaptive_group = p.calls.size() == 1;
        if (prepared->adaptive_group) {
          prepared->cpu_group = execution_internal::maximum_cpu_group;
          if (throughput && range) {
            const auto views = range->reads.size() + range->writes.size();
            // Reserve wider packets only when the range has enough views per
            // worker.
            if (p.layouts.size() / views >
                state_->cpu_count * execution_internal::throughput_cpu_group) {
              prepared->throughput_group = true;
              if (automatic_zero && state_->cpu_count > 1)
                prepared->initialization =
                    execution_internal::HostOutputInitialization::SmallTiles;
              prepared->cpu_group = execution_internal::throughput_cpu_group;
            }
          }
        }
      } else if (option) {
        if (std::strcmp(option, "1") == 0)
          prepared->cpu_group = 1;
        else if (std::strcmp(option, "2") == 0)
          prepared->cpu_group = 2;
        else if (std::strcmp(option, "4") == 0)
          prepared->cpu_group = 4;
        else if (std::strcmp(option, "8") == 0)
          prepared->cpu_group = 8;
        else if (std::strcmp(option, "16") == 0)
          prepared->cpu_group = execution_internal::maximum_cpu_group;
        else
          return Answer(
              {ErrorCode::InvalidArgument, "invalid physical CPU group"});
      }
    }
    const char* inline_cpu = std::getenv("PHOTOSPIDER_PHYSICAL_INLINE_CPU");
    using execution_internal::InlineCpu;
    InlineCpu mode = InlineCpu::Bounded;
    if (inline_cpu && !std::strcmp(inline_cpu, "0"))
      mode = InlineCpu::Off;
    else if (inline_cpu && !std::strcmp(inline_cpu, "copy"))
      mode = InlineCpu::Copy;
    else if (inline_cpu && !std::strcmp(inline_cpu, "serial"))
      mode = InlineCpu::Serial;
    else if (inline_cpu && std::strcmp(inline_cpu, "bounded"))
      return Answer({ErrorCode::InvalidArgument,
                     "inline CPU must be 0, copy, bounded or serial"});
    if (mode != InlineCpu::Off && execution_internal::serial_host_block(p))
      prepared->inline_cpu = mode;
    bool needs_native = false;
    for (const auto& tile : p.tiles)
      needs_native |= tile.domain != physical::Domain::Host;
    for (const auto& task : p.tasks)
      needs_native |=
          task.scratch[1] != 0 || task.scratch[2] != 0 ||
          p.placements[task.placement].domain != physical::Domain::Host;
    if (needs_native) {
      std::shared_ptr<gpu_internal::Device> device;
      {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->closed)
          return Answer({ErrorCode::Cancelled, "context stopped"});
        if (!state_->device)
          state_->device = gpu_internal::Device::create(
              std::make_shared<ResourceBudget>(state_->budget));
        device = state_->device;
      }
      auto native = execution_internal::prepare_native_allocations(p, device);
      if (!native.ok())
        return Answer(native.status());
      prepared->native = native.take_value();
    }
    const auto reserve = [&](auto& values, std::size_t size) {
      const auto previous = values.capacity();
      values.reserve(size);
      core_internal::ResourceMetadataAccess::commit(
          prepared->metadata,
          (values.capacity() - previous) * sizeof(values[0]));
    };
    if (!range) {
      reserve(prepared->layouts, p.layouts.size());
      reserve(prepared->task_bindings, p.tasks.size());
      reserve(prepared->binding_ids, binding_count);
      for (const auto& layout : p.layouts)
        prepared->layouts.push_back(kernel_layout(layout));
    }
    reserve(prepared->blocks, p.blocks.size());
    reserve(prepared->kernels, p.tasks.size());
    prepared->kernels.resize(p.tasks.size());
    const char* credit_setting =
        std::getenv("PHOTOSPIDER_PHYSICAL_WORK_CREDITS");
    const bool auto_credits =
        !credit_setting || !std::strcmp(credit_setting, "auto");
    if (!auto_credits && std::strcmp(credit_setting, "0") &&
        std::strcmp(credit_setting, "1") && std::strcmp(credit_setting, "2"))
      return Answer({ErrorCode::InvalidArgument,
                     "physical work credits must be auto, 0, 1 or 2"});
    if ((auto_credits || std::strcmp(credit_setting, "0")) &&
        !prepared->native &&
        std::any_of(p.kernels.begin(), p.kernels.end(),
                    [](const auto& k) { return k.abi_version == 9; })) {
      if (auto_credits && p.blocks.size() == 1 &&
          p.blocks.front().end == physical::EndKind::Return) {
        prepared->automatic_credit_lanes =
            execution_internal::single_lane_work_kernel(plan) ? 1 : 2;
      }
      prepared->lane_credits = !auto_credits;
      prepared->compact_work =
          auto_credits || !std::strcmp(credit_setting, "2");
    }
    std::optional<plugin_internal::KernelPreparationWorkspace> workspace;
    const char* reuse = std::getenv("PHOTOSPIDER_PHYSICAL_PREPARE_WORKSPACE");
    const bool automatic = !reuse || std::strcmp(reuse, "auto") == 0;
    if (!automatic && std::strcmp(reuse, "0") && std::strcmp(reuse, "1"))
      return Answer({ErrorCode::InvalidArgument,
                     "physical preparation workspace must be auto, 0 or 1"});
    const bool reuse_queries =
        automatic ? std::any_of(p.calls.begin(), p.calls.end(),
                                [](const auto& call) {
                                  return call.tasks.size() >= 1024;
                                })
                  : std::strcmp(reuse, "1") == 0;
    if (reuse_queries && !prepared->native && p.tasks.size() > 1)
      workspace.emplace(p, state_->budget);
    for (std::size_t ti = 0; ti < p.tasks.size(); ++ti) {
      const auto& task = p.tasks[ti];
      const auto& placement = p.placements[task.placement];
      if (placement.backend == physical::Backend::Gpu && !state_->gpu_count)
        return Answer({ErrorCode::BackendUnavailable,
                       "GPU submission placement is unavailable"});
      const auto* binding =
          task.call == physical::none ? nullptr : &plan.calls()[task.call];
      if (task.kind == physical::TaskKind::Copy &&
          placement.backend == physical::Backend::Gpu) {
        auto device = prepared->native->device;
        auto raw = device->prepare_copy(p.layouts[task.reads[0].layout]);
        if (!raw.ok())
          return Answer(raw.status());
        auto kernel =
            PreparedKernel::adopt(raw.value(), device, state_->budget);
        if (!kernel.ok()) {
          raw.value().release(raw.value().context);
          return Answer(kernel.status());
        }
        prepared->kernels[ti] = kernel.take_value();
      } else if (task.kind != physical::TaskKind::Copy) {
        const auto device =
            prepared->native ? prepared->native->device : nullptr;
        auto service =
            device ? device->preparation_service() : ps_native_gpu_service_v2{};
        auto kernel =
            workspace
                ? workspace->prepare(*binding->prepared,
                                     static_cast<physical::Id>(ti),
                                     binding->outputs)
                : binding->prepared->prepare_kernel(
                      p, static_cast<physical::Id>(ti), binding->outputs,
                      device ? &service : nullptr, device, state_->budget);
        if (!kernel.ok())
          return Answer(kernel.status());
        prepared->kernels[ti] = kernel.take_value();
      }
      if (!range) {
        auto& ids = prepared->binding_ids;
        const auto read_start = ids.size();
        if (!shared.contains(ti) || ti == shared.first)
          for (const auto& read : task.reads)
            ids.push_back(read.tile);
        if (ids.size() - read_start > 1) {
          const auto first = ids.begin() + read_start;
          std::sort(first, ids.end());
          ids.erase(std::unique(first, ids.end()), ids.end());
        }
        prepared->task_bindings.push_back({read_start, ids.size()});
        for (auto tile : task.writes) {
          auto port = physical::none;
          if (binding) {
            auto found = std::find(binding->outputs.begin(),
                                   binding->outputs.end(), p.tiles[tile].value);
            if (found != binding->outputs.end())
              port =
                  static_cast<std::uint32_t>(found - binding->outputs.begin());
          }
          ids.push_back(port);
        }
      }
      prepared->maximum_reads =
          std::max(prepared->maximum_reads, task.reads.size());
      prepared->maximum_writes =
          std::max(prepared->maximum_writes, task.writes.size());
    }
    workspace.reset();
    if (p.blocks.size() == 1 &&
        p.blocks.front().end == physical::EndKind::Return) {
      prepared->produced_identities =
          std::count_if(p.values.begin(), p.values.end(), [](const auto& v) {
            return v.kind == physical::ValueKind::Produced;
          });
    }
    for (const auto& block : p.blocks) {
      prepared->maximum_calls =
          std::max(prepared->maximum_calls, block.calls.size());
      std::uint64_t output_count = 0;
      bool host_only =
          !block.reservation.outputs[1] && !block.reservation.outputs[2] &&
          !block.reservation.scratch[0][1] && !block.reservation.scratch[0][2];
      std::uint32_t cpu_tasks = 0, chains = 0;
      std::array<std::uint32_t, 2> segments{};
      std::uint64_t work =
          1 + p.tasks.size() + p.calls.size() + 3 * p.tiles.size();
      auto add = [&](std::uint64_t value) {
        if (!core_internal::checked_add(work, value, &work))
          throw std::bad_alloc();
      };
      for (auto ti : block.tasks) {
        const auto& task = p.tasks[ti];
        const auto backend = p.placements[task.placement].backend;
        cpu_tasks += backend == physical::Backend::Cpu;
        host_only &=
            p.placements[task.placement].domain == physical::Domain::Host;
        output_count += task.writes.size();
        // Match only reciprocal first neighbors. A matched vertex has at
        // most one incoming and one outgoing edge, so these are disjoint
        // dependency chains. Each chain can occupy just one lane at a time.
        const auto* predecessor = task.predecessors.empty()
                                      ? nullptr
                                      : &p.tasks[task.predecessors.front()];
        if (!predecessor || predecessor->successors.front() != ti) {
          ++chains;
          ++segments[static_cast<unsigned>(backend)];
        } else if (p.placements[predecessor->placement].backend != backend) {
          ++segments[static_cast<unsigned>(backend)];
        }
        add(5 + 2 * task.reads.size() + 2 * task.writes.size() +
            task.successors.size());
        if (task.kind == physical::TaskKind::Copy) {
          const auto& layout = p.layouts[task.reads[0].layout];
          std::uint64_t samples = 1;
          for (unsigned axis = 0; axis < layout.rank; ++axis)
            if (!core_internal::checked_multiply(samples, layout.shape[axis],
                                                 &samples))
              throw std::bad_alloc();
          add(samples);
        }
      }
      for (auto ci : block.calls) {
        add(3);
        for (auto vi : p.calls[ci].returns)
          add(2 * p.values[vi].tiles.size());
      }
      for (const auto& edge : block.edges) {
        for (auto vi : edge.arguments)
          add(2 * p.values[vi].tiles.size());
        for (auto vi : edge.live_values)
          add(2 * p.values[vi].tiles.size());
      }
      for (auto vi : block.return_values)
        add(2 * p.values[vi].tiles.size());
      // The number of whole chains and the number of same-backend
      // segments independently bound that backend's simultaneous work.
      // BlockMemory requires one CPU bookkeeping lane even in an empty block.
      const std::array<std::uint32_t, 2> block_lanes{
          std::max(1U, std::min(chains, segments[0])),
          std::min(chains, segments[1])};
      const bool host_outputs = host_only && cpu_tasks == block.tasks.size();
      if (host_outputs && p.blocks.size() == 1 && !prepared->native &&
          !state_->tile_cache.limit())
        prepared->private_outputs = execution_internal::private_host_range(p);
      prepared->blocks.push_back(
          {work, block_lanes,
           host_outputs ? std::optional<std::uint64_t>(output_count)
                        : std::nullopt});
      for (unsigned i = 0; i < block_lanes.size(); ++i)
        prepared->maximum_lanes[i] =
            std::max(prepared->maximum_lanes[i], block_lanes[i]);
      prepared->maximum_cpu_tasks =
          std::max(prepared->maximum_cpu_tasks, cpu_tasks);
    }
    {
      ResourceAllocationScope scope(state_->budget);
      prepared->publications = decltype(prepared->publications){};
      prepared->publications.resize(p.values.size());
      for (const auto& call : p.calls)
        for (auto vi : call.returns) {
          auto status = prepared->prepare_result_directory(vi);
          if (!status.ok())
            return Answer(status);
        }
      for (const auto& block : p.blocks)
        for (auto vi : block.return_values) {
          auto status = prepared->prepare_result_directory(vi);
          if (!status.ok())
            return Answer(status);
        }
    }
    if (!plan.current())
      return Answer(stale());
    PhysicalPreparedPlan result;
    result.state_ = std::move(prepared);
    return Answer(std::move(result));
  } catch (const std::bad_alloc&) {
    return Answer({ErrorCode::ResourceExhausted, {}});
  } catch (...) {
    return Answer({ErrorCode::OperationFailed, {}});
  }
}
Result<PhysicalRunHandle> PhysicalExecutionContext::submit(
    const PhysicalPreparedPlan& plan, const ExecutionBindings& bindings,
    const CancellationToken& cancellation, ExecutionOptions options,
    executor_sdk::CheckedHostBindings* checked_inputs) {
  using Answer = Result<PhysicalRunHandle>;
  if (!plan.state_ || plan.state_->context != state_ || !plan.plan().current())
    return Answer(stale());
  if (!options.maximum_block_activations || !options.maximum_work ||
      options.maximum_parallelism > 4096)
    return Answer({ErrorCode::InvalidArgument, "invalid Run limits"});
  try {
    std::shared_ptr<CoordinatorSlot> retired;
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      if (state_->closed)
        return Answer({ErrorCode::Cancelled, "context stopped"});
      retired = state_->take_idle_coordinators();
    }
    // Return completed overflow capacity before the next Run's admission,
    // without holding the Context mutex across thread-local cleanup.
    CoordinatorSlot::join_all(std::move(retired));
    const auto configured = [&](std::uint32_t limit) {
      return options.maximum_parallelism
                 ? std::min(options.maximum_parallelism, limit)
                 : limit;
    };
    const auto task_lane_limit =
        std::min(plan.state_->maximum_cpu_tasks, configured(state_->cpu_count));
    const auto lanes =
        std::min(plan.state_->maximum_lanes[0], configured(state_->cpu_count));
    const auto gpu_lanes =
        std::min(plan.state_->maximum_lanes[1], configured(state_->gpu_count));
    const auto& p = plan.plan().program();
    // A packet cannot cross a call, exceed the FIFO credit, or use workers
    // beyond this Run's lane grant. Preserve the packet width derived from
    // the task count when dependencies reduce the scratch lane count.
    const auto task_share =
        std::max(1U, plan.state_->max_tasks_in_call / task_lane_limit);
    const auto cpu_group = std::min(
        {plan.state_->cpu_group, state_->workers.queue_capacity(), task_share});
    std::uint64_t frame_bytes =
        execution_internal::TileView::metadata_bytes + 512 +
        p.tiles.size() * (2 * sizeof(execution_internal::TileOwner) +
                          sizeof(std::uint32_t) + 1);
    auto lane_bytes =
        sizeof(RunState::LaneInvocation) +
        plan.state_->maximum_reads *
            (sizeof(ps_kernel_const_view_v8) + sizeof(std::uint64_t)) +
        plan.state_->maximum_writes * sizeof(ps_kernel_mutable_view_v8);
    if (plan.state_->range_first_task)
      lane_bytes += (plan.state_->maximum_reads + plan.state_->maximum_writes) *
                    sizeof(ps_kernel_layout_v8);
    if (!core_internal::checked_multiply_add(
            p.values.size(),
            3 * sizeof(std::shared_ptr<execution_internal::ValueIdentity>) +
                3 * sizeof(ResultRef),
            frame_bytes, &frame_bytes))
      return Answer({ErrorCode::ResourceExhausted, "Run metadata overflow"});
    if (!core_internal::checked_multiply_add(lanes * cpu_group + gpu_lanes,
                                             sizeof(RunState::Work),
                                             frame_bytes, &frame_bytes) ||
        !core_internal::checked_multiply_add(lanes + gpu_lanes, lane_bytes,
                                             frame_bytes, &frame_bytes) ||
        !core_internal::checked_add(frame_bytes, plan.state_->schedule_bytes,
                                    &frame_bytes))
      return Answer({ErrorCode::ResourceExhausted, "Run metadata overflow"});
    auto retained_bytes =
        sizeof(RunState) + 1024 +
        p.tiles.size() * sizeof(execution_internal::TileOwner) +
        p.values.size() *
            (2 * sizeof(std::shared_ptr<execution_internal::ValueIdentity>) +
             sizeof(ResultRef)) +
        (options.on_call_retired
             ? std::max<std::size_t>(1, plan.state_->maximum_calls) *
                   sizeof(std::optional<execution_internal::DeliveryRecord>)
             : 0);
    if (options.on_call_retired &&
        !core_internal::checked_multiply_add(plan.state_->maximum_calls, 512,
                                             frame_bytes, &frame_bytes))
      return Answer({ErrorCode::ResourceExhausted, "Run metadata overflow"});
    std::uint64_t total;
    if (!core_internal::checked_add(frame_bytes, retained_bytes, &total))
      return Answer({ErrorCode::ResourceExhausted, "Run metadata overflow"});
    // Bootstrap the independent counters before attributing this Run's
    // reservations. Their lease holds only a weak counter reference.
    core_internal::ResourceMetadataScope bootstrap(state_->budget, {});
    std::uint64_t observation_bytes;
    if (!core_internal::checked_multiply_add(
            options.trace_capacity,
            sizeof(ExecutionTaskTiming) + sizeof(ExecutionCallTiming),
            sizeof(execution_internal::DiagnosticsState) +
                sizeof(core_internal::MetadataObservation) + 64,
            &observation_bytes))
      return Answer({ErrorCode::ResourceExhausted, "trace metadata overflow"});
    auto observation_lease = state_->budget.reserve(
        ResourceCapacity::host(observation_bytes, observation_bytes));
    if (!observation_lease.ok())
      return Answer(observation_lease.status());
    auto diagnostics = std::make_shared<execution_internal::DiagnosticsState>();
    diagnostics->metadata = observation_lease.take_value();
    core_internal::ResourceMetadataAccess::commit(
        diagnostics->metadata, sizeof(execution_internal::DiagnosticsState));
    diagnostics->metadata_observation =
        std::make_shared<core_internal::MetadataObservation>();
    core_internal::ResourceMetadataAccess::commit(
        diagnostics->metadata, sizeof(core_internal::MetadataObservation));
    core_internal::ResourceMetadataAccess::attribute(
        diagnostics->metadata, diagnostics->metadata_observation);
    core_internal::ResourceMetadataScope observation(
        state_->budget, diagnostics->metadata_observation);
    auto reserved =
        state_->budget.reserve(ResourceCapacity::host(total, total));
    if (!reserved.ok())
      return Answer(reserved.status());
    auto bound =
        bind_inputs(*plan.state_, bindings, reserved.value(), checked_inputs);
    if (!bound.ok())
      return Answer(bound.status());
    auto run = std::make_shared<RunState>();
    run->metadata = reserved.take_value();
    core_internal::ResourceMetadataAccess::commit(run->metadata,
                                                  sizeof(RunState));
    for (auto* status :
         {&run->abort_status, &run->block_status, &run->admission_failure}) {
      status->message.reserve(PS_KERNEL_MESSAGE_CAPACITY_V8);
      core_internal::ResourceMetadataAccess::commit(
          run->metadata, status->message.capacity() + 1);
    }
    run->diagnostics = std::move(diagnostics);
    run->result.diagnostics.host_epoch_ns = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            run->epoch.time_since_epoch())
            .count());
    run->diagnostics->snapshot.host_epoch_ns =
        run->result.diagnostics.host_epoch_ns;
    run->diagnostics->tasks.resize(options.trace_capacity);
    core_internal::ResourceMetadataAccess::commit(
        run->diagnostics->metadata,
        run->diagnostics->tasks.capacity() * sizeof(ExecutionTaskTiming));
    run->diagnostics->calls.resize(options.trace_capacity);
    core_internal::ResourceMetadataAccess::commit(
        run->diagnostics->metadata,
        run->diagnostics->calls.capacity() * sizeof(ExecutionCallTiming));
    run->frame_metadata = frame_bytes;
    run->prepared = plan.state_;
    if (run->prepared->lane_credits && lanes) {
      auto credits = core_internal::WorkCredits::create(state_->budget, lanes);
      if (!credits.ok())
        return Answer(credits.status());
      run->work_credits = credits.take_value();
    }
    run->use_automatic_credits =
        plan.state_->automatic_credit_lanes &&
        task_lane_limit >= plan.state_->automatic_credit_lanes;
    run->lanes = lanes;
    run->cpu_group = cpu_group;
    run->issue_group = run->prepared->adaptive_group ? 1 : cpu_group;
    run->gpu_lanes = gpu_lanes;
    run->options = std::move(options);
    run->remaining_work = run->options.maximum_work;
    run->remaining_stages = run->options.maximum_refinement_stages;
    run->cancellation = cancellation;
    if (run->prepared->fast_cpu_cancel)
      run->bind_cpu_cancellation();
    run->initial = bound.take_value();
    run->input_identities = run->initial.identities;
    core_internal::ResourceMetadataAccess::commit(
        run->metadata,
        run->input_identities.capacity() * sizeof(run->input_identities[0]));
    if (run->options.on_call_retired) {
      run->records.resize(
          std::max<std::size_t>(1, run->prepared->maximum_calls));
      core_internal::ResourceMetadataAccess::commit(
          run->metadata, run->records.capacity() * sizeof(run->records[0]));
    }
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->closed)
      return Answer({ErrorCode::Cancelled, "context stopped"});
    state_->runs.erase(
        std::remove_if(state_->runs.begin(), state_->runs.end(),
                       [](const auto& weak) {
                         auto run = weak.lock();
                         if (!run)
                           return true;
                         std::lock_guard<std::mutex> lock(run->mutex);
                         return run->terminal;
                       }),
        state_->runs.end());
    if (state_->runs.size() >= state_->maximum_runs ||
        state_->next_run == UINT64_MAX)
      return Answer({ErrorCode::ResourceExhausted, "context Run limit"});
    run->id = state_->next_run++;
    state_->runs.push_back(run);
    try {
      bool reused = false;
      for (const auto& slot : state_->coordinators)
        if (slot->submit(slot, run)) {
          reused = true;
          break;
        }
      if (!reused) {
        // Track the whole coordinator lifetime, not just Run::terminal or a
        // weak Run owner: provider destruction can still be in progress after
        // both have disappeared. Only the two permanent slots stay reusable.
        auto created =
            execution_internal::CoordinatorSlot::create(state_->budget);
        if (!created.ok())
          throw created.status();
        auto slot = created.take_value();
        slot->submit(slot, run, true);
        slot->next = std::move(state_->temporary_coordinators);
        state_->temporary_coordinators = std::move(slot);
      }
    } catch (...) {
      state_->runs.pop_back();
      throw;
    }
    PhysicalRunHandle result;
    result.state_ = std::move(run);
    return Answer(std::move(result));
  } catch (const Status& status) {
    return Answer(status);
  } catch (const std::bad_alloc&) {
    return Answer({ErrorCode::ResourceExhausted, {}});
  } catch (...) {
    return Answer({ErrorCode::OperationFailed, {}});
  }
}
const ExecutionPlan& PhysicalPreparedPlan::plan() const {
  if (!state_)
    throw std::logic_error("invalid prepared plan");
  return state_->plan;
}
bool PhysicalRunHandle::request_cancel() const noexcept {
  return state_ && state_->cancel();
}
PhysicalExecutionObservation PhysicalRunHandle::observation() const noexcept {
  PhysicalExecutionObservation result;
  if (state_)
    result.state_ = state_->diagnostics;
  return result;
}
ExecutionDiagnostics PhysicalExecutionObservation::snapshot() const noexcept {
  if (!state_)
    return {};
  std::lock_guard<std::mutex> lock(state_->mutex);
  auto result = state_->snapshot;
  result.memory = state_->memory.snapshot();
  result.metadata = state_->metadata_observation->snapshot();
  return result;
}
std::size_t PhysicalExecutionObservation::copy_task_timings(
    ExecutionTaskTiming* target, std::size_t capacity) const noexcept {
  if (!state_ || !target)
    return 0;
  std::lock_guard<std::mutex> lock(state_->mutex);
  const auto count = std::min(capacity, state_->task_count);
  std::copy_n(state_->tasks.data(), count, target);
  return count;
}
std::size_t PhysicalExecutionObservation::copy_call_timings(
    ExecutionCallTiming* target, std::size_t capacity) const noexcept {
  if (!state_ || !target)
    return 0;
  std::lock_guard<std::mutex> lock(state_->mutex);
  const auto count = std::min(capacity, state_->call_count);
  std::copy_n(state_->calls.data(), count, target);
  return count;
}
ps_kernel_status_v8 PhysicalRunHandle::join(
    ExecutionResult& output, ps_executor_failure_v1& detail) const {
  if (!state_)
    return kernel_failure(ErrorCode::InvalidArgument, "invalid Run handle");
  std::unique_lock<std::mutex> lock(state_->mutex);
  if (!state_->terminal && state_->delivery_id == std::this_thread::get_id())
    return kernel_failure(ErrorCode::InvalidArgument,
                          "observer cannot join its own Run");
  state_->terminal_changed.wait(lock, [&] { return state_->terminal; });
  if (!state_->abort_status.ok()) {
    const auto& d = state_->abort_status.detail;
    detail = {};
    detail.origin = static_cast<std::uint32_t>(d.origin);
    detail.scope = static_cast<std::uint32_t>(d.scope);
    detail.node = d.node_id;
    detail.input = d.input_id;
    detail.flags = (d.atom ? 1U : 0U) | (d.call_sequence ? 2U : 0U) |
                   (d.task_id ? 4U : 0U);
    if (d.atom) {
      detail.output_index = d.atom->output_index;
      detail.rank = d.atom->rank;
      std::copy_n(d.atom->coordinate.data(), 8, detail.coordinate);
    }
    detail.task = d.task_id.value_or(0);
    detail.sequence = d.call_sequence.value_or(0);
    return kernel_failure(state_->abort_status);
  }
  try {
    output = state_->result;
    output.diagnostics.memory = state_->diagnostics->memory.snapshot();
    output.diagnostics.metadata =
        state_->diagnostics->metadata_observation->snapshot();
    return {};
  } catch (const std::bad_alloc&) {
    return kernel_failure(ErrorCode::ResourceExhausted);
  }
}
bool PhysicalExecutionContext::release_cached_tiles() const {
  return state_->tile_cache.clear();
}
std::weak_ptr<executor_sdk::HostInputCache>
PhysicalExecutionContext::input_cache() const noexcept {
  return std::shared_ptr<executor_sdk::HostInputCache>(state_,
                                                       &state_->input_cache);
}
Result<ResourceBudget> PhysicalExecutionContext::resource_budget() const {
  return Result<ResourceBudget>(state_->budget);
}
std::uint32_t PhysicalExecutionContext::cpu_workers() const noexcept {
  return state_->cpu_count;
}
std::string PhysicalExecutionContext::native_device_description() const {
  std::shared_ptr<gpu_internal::Device> device;
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    device = state_->device;
  }
  return device ? device->description() : std::string{};
}
}  // namespace ps
