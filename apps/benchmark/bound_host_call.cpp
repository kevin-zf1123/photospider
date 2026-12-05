#include "apps/benchmark/bound_host_call.hpp"

#include <algorithm>
#include <memory>
#include <utility>

#include "photospider/core/callback_environment.hpp"
#include "photospider/core/checked_math.hpp"
#include "photospider/core/resource_observation.hpp"
#include "sdk/execution/provider.hpp"
#include "src/lib/data/result_window_access.hpp"

namespace ps::benchmark {
Result<std::shared_ptr<BoundHostCall>> BoundHostCall::prepare(
    const ExecutionPlan& plan, const ExecutionBindings& bindings,
    const ResourceBudget& budget) try {
  using Answer = Result<std::shared_ptr<BoundHostCall>>;
  if (!plan.current())
    return Answer({ErrorCode::Stale, "stale Plan"});
  const auto& p = plan.program();
  if (p.blocks.size() != 1 || p.blocks[0].end != physical::EndKind::Return ||
      p.calls.size() != 1 || p.tasks.size() != 1 ||
      p.tasks[0].kind != physical::TaskKind::Kernel || p.tasks[0].call != 0 ||
      !plan.calls()[0].prepared->traits().side_effect_free)
    return Answer({ErrorCode::BackendUnavailable,
                   "requires one pure terminal Host kernel"});
  const auto& t = p.tasks.front();
  const auto& placement = p.placements[t.placement];
  if (placement.backend != physical::Backend::Cpu ||
      placement.domain != physical::Domain::Host || t.scratch[1] ||
      t.scratch[2] || p.kernels[t.kernel].abi_version != 8)
    return Answer({ErrorCode::BackendUnavailable, "requires CPU Host ABI 8"});
  for (auto input : p.inputs)
    if (p.values[input].input_layout != physical::InputLayout::DirectTiles)
      return Answer(
          {ErrorCode::BackendUnavailable, "requires DirectTiles inputs"});
  for (const auto& output : plan.outputs()) {
    auto vi = p.blocks[0].return_values[output.second];
    if (std::find(plan.calls()[0].outputs.begin(),
                  plan.calls()[0].outputs.end(),
                  vi) == plan.calls()[0].outputs.end())
      return Answer(
          {ErrorCode::BackendUnavailable, "requires returned kernel outputs"});
  }
  // Validation requires a sealed descriptor for each supplied Result. Its
  // coverage and backing are immutable for the rest of preparation.
  auto checked = executor_sdk::validate_bindings(plan, bindings, budget);
  if (!checked.ok())
    return Answer(checked);
  auto prepared = plan.calls()[0].prepared->prepare_kernel(
      p, 0, plan.calls()[0].outputs, nullptr, nullptr, budget);
  if (!prepared.ok())
    return Answer(prepared.status());
  std::uint64_t bytes = sizeof(BoundHostCall);
  if (!core_internal::checked_multiply_add(
          p.layouts.size(), sizeof(ps_kernel_layout_v8), bytes, &bytes) ||
      !core_internal::checked_multiply_add(
          t.reads.size(),
          sizeof(std::shared_ptr<const CpuStorage>) + sizeof(std::uint64_t) +
              sizeof(ps_kernel_const_view_v8),
          bytes, &bytes) ||
      !core_internal::checked_multiply_add(
          t.writes.size(),
          sizeof(MutableBuffer) + sizeof(ps_kernel_mutable_view_v8) +
              sizeof(ps_kernel_const_view_v8),
          bytes, &bytes))
    return Answer(
        {ErrorCode::ResourceExhausted, "bound session size overflow"});
  auto lease = budget.reserve(ResourceCapacity::host(bytes, bytes));
  if (!lease.ok())
    return Answer(lease.status());
  auto s = std::shared_ptr<BoundHostCall>(new BoundHostCall);
  s->metadata_ = lease.take_value();
  s->plan_ = plan;
  s->kernel_ = prepared.take_value();
  core_internal::ResourceMetadataAccess::commit(s->metadata_,
                                                sizeof(BoundHostCall));
  auto reserve = [&](auto& array, std::size_t size) {
    array.reserve(size);
    core_internal::ResourceMetadataAccess::commit(
        s->metadata_, array.capacity() * sizeof(array[0]));
  };
  reserve(s->layouts_, p.layouts.size());
  reserve(s->inputs_, t.reads.size());
  reserve(s->identities_, t.reads.size());
  reserve(s->reads_, t.reads.size());
  reserve(s->outputs_, t.writes.size());
  reserve(s->writes_, t.writes.size());
  reserve(s->results_, t.writes.size());
  for (const auto& layout : p.layouts)
    s->layouts_.push_back(kernel_layout(layout));
  for (const auto& read : t.reads) {
    const auto& tile = p.tiles[read.tile];
    const auto& value = p.values[tile.value];
    if (value.kind != physical::ValueKind::Input ||
        tile.domain != physical::Domain::Host)
      return Answer({ErrorCode::BackendUnavailable,
                     "bound read requires external Host input"});
    const auto& name = plan.input_declarations()[value.owner].name;
    auto owner = std::find_if(bindings.inputs.begin(), bindings.inputs.end(),
                              [&](const auto& b) { return b.name == name; });
    if (owner == bindings.inputs.end())
      return Answer({ErrorCode::InvalidArgument, "missing session binding"});
    auto facts = owner->result.descriptor();
    if (!facts.ok())
      return Answer(facts.status());
    auto region = plan.input_tile_grids()[value.owner][tile.member].region(
        tile.tile_index);
    if (!region.ok())
      return Answer(region.status());
    auto span = execution_internal::ResultWindowAccess::binding_span(
        owner->result, facts.value(), tile.member, tile.tile_index,
        region.value());
    if (!span.ok())
      return Answer(span.status());
    const auto& layout = p.layouts[read.layout];
    auto offset = span.value().byte_address(layout.origin.data(), layout.rank);
    if (!offset.ok())
      return Answer(offset.status());
    auto retained = budget.reference(span.value().storage());
    if (!retained.ok())
      return Answer(retained.status());
    s->inputs_.push_back(retained.take_value());
    s->identities_.push_back(owner->result.object_id());
    const auto storage = s->inputs_.back()->bytes();
    if (offset.value() < layout.byte_offset ||
        offset.value() - layout.byte_offset > storage.size() ||
        tile.bytes > storage.size() - (offset.value() - layout.byte_offset))
      return Answer({ErrorCode::TypeMismatch, "invalid bound input range"});
    s->reads_.push_back({storage.data() + (offset.value() - layout.byte_offset),
                         tile.bytes, layout.byte_offset,
                         &s->layouts_[read.layout], PS_KERNEL_DOMAIN_HOST_V8,
                         read.port, tile.member, 0, tile.tile_index});
  }
  auto allocator = budget.allocator();
  for (auto id : t.writes) {
    const auto& tile = p.tiles[id];
    const auto& ports = plan.calls()[0].outputs;
    auto port = std::find(ports.begin(), ports.end(), tile.value);
    if (port == ports.end() || tile.domain != physical::Domain::Host)
      return Answer(
          {ErrorCode::BackendUnavailable, "requires public Host output"});
    auto made = allocator.allocate_aligned(tile.bytes, tile.alignment);
    if (!made.ok())
      return Answer(made.status());
    s->outputs_.push_back(made.take_value());
    ps_kernel_mutable_view_v8 v{
        s->outputs_.back().data(),
        tile.bytes,
        p.layouts[tile.layout].byte_offset,
        &s->layouts_[tile.layout],
        PS_KERNEL_DOMAIN_HOST_V8,
        static_cast<std::uint32_t>(port - ports.begin()),
        tile.member,
        0,
        tile.tile_index};
    s->writes_.push_back(v);
    for (const auto& named : plan.outputs()) {
      if (p.blocks.front().return_values[named.second] != tile.value)
        continue;
      const auto& members = plan.output_requests().at(named.first).members;
      const auto member = members.find(tile.member);
      if (member != members.end() && member->second.contains(tile.tile_index)) {
        s->results_.push_back({v.allocation, v.bytes, v.byte_offset, v.layout,
                               v.domain, v.port, v.member, 0, v.tile_index});
        break;
      }
    }
  }
  auto& inv = s->invocation_;
  if (t.scratch[0]) {
    auto made = allocator.allocate(t.scratch[0]);
    if (!made.ok())
      return Answer(made.status());
    s->scratch_ = made.take_value();
    s->scratch_view_ = {s->scratch_.data(), t.scratch[0],
                        PS_KERNEL_DOMAIN_HOST_V8, 0};
    inv.scratch = &s->scratch_view_;
    inv.scratch_count = 1;
  }
  inv.inputs = s->reads_.data();
  inv.input_count = s->reads_.size();
  inv.input_object_ids = s->identities_.data();
  inv.outputs = s->writes_.data();
  inv.output_count = s->writes_.size();
  inv.parameters = t.parameters.data();
  inv.parameter_bytes = t.parameters.size();
  inv.cancellation = {nullptr, [](const void*) -> std::uint32_t { return 0; }};
  s->kernel_.bind(&inv);
  if (!plan.current())
    return Answer({ErrorCode::Stale, "stale Plan"});
  return Answer(std::move(s));
} catch (const std::bad_alloc&) {
  return Result<std::shared_ptr<BoundHostCall>>(
      {ErrorCode::ResourceExhausted, "session preparation failed"});
}

Status BoundHostCall::execute(Observer observer, void* context) {
  const auto lifetime = shared_from_this();
  if (busy_.test_and_set(std::memory_order_acquire))
    return {ErrorCode::InvalidArgument, "session is already executing"};
  struct Guard {
    std::atomic_flag& busy;
    ~Guard() { busy.clear(std::memory_order_release); }
  } guard{busy_};
  if (!plan_.current())
    return {ErrorCode::Stale, "stale Plan"};
  auto result = kernel_.invoke(invocation_);
  if (!plan_.current())
    return {ErrorCode::Stale, "stale Plan"};
  if (result.code)
    return kernel_status(result);
  Status delivery;
  if (observer) {
    try {
      core_internal::CallbackEnvironment env;
      if (!env.active())
        return {ErrorCode::OperationFailed, "observer floating environment"};
      observer(context, results_.data(), results_.size());
    } catch (...) {
      delivery = {ErrorCode::OperationFailed, "bound session observer failed"};
    }
  }
  if (!plan_.current())
    return {ErrorCode::Stale, "stale Plan"};
  return delivery;
}
}  // namespace ps::benchmark
