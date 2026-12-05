#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <set>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "photospider/core/checked_math.hpp"
#include "photospider/core/resource_allocator.hpp"
#include "photospider/data/result_device_access.hpp"
#include "sdk/execution/checked_host_bindings.hpp"
#include "sdk/execution/provider.hpp"
#include "sdk/program/value_tiles.hpp"
#include "src/lib/data/result_window_access.hpp"
namespace ps::executor_sdk {
namespace {
// The monotonic arena charges its chunks to the destination root. Store the
// allocator's original pointer before the aligned PMR slice for deallocation.
class BindingScratch final : public std::pmr::memory_resource {
 public:
  explicit BindingScratch(const ResourceBudget& budget) : bytes_(budget) {}

 private:
  ResourceAllocator<std::byte> bytes_;
  void* do_allocate(std::size_t bytes, std::size_t alignment) override {
    const auto extra = sizeof(std::byte*) + (alignment - 1);
    if (bytes > std::numeric_limits<std::size_t>::max() - extra)
      throw std::bad_alloc();
    auto* raw = bytes_.allocate(bytes + extra);
    void* slice = raw + sizeof(raw);
    auto space = bytes + alignment - 1;
    std::align(alignment, bytes, slice, space);
    std::memcpy(static_cast<std::byte*>(slice) - sizeof(raw), &raw,
                sizeof(raw));
    return slice;
  }
  void do_deallocate(void* slice, std::size_t bytes,
                     std::size_t alignment) override {
    std::byte* raw;
    std::memcpy(&raw, static_cast<std::byte*>(slice) - sizeof(raw),
                sizeof(raw));
    bytes_.deallocate(raw, bytes + sizeof(raw) + (alignment - 1));
  }
  bool do_is_equal(
      const std::pmr::memory_resource& other) const noexcept override {
    return this == &other;
  }
};
}  // namespace
bool HostInputCache::lookup(const std::shared_ptr<const void>& plan_owner,
                            const ExecutionPlan& plan,
                            const ExecutionBindings& bindings,
                            CheckedHostBindings* out) {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto& declarations = plan.input_declarations();
  if (plan_owner_.owner_before(plan_owner) ||
      plan_owner.owner_before(plan_owner_) ||
      bindings.inputs.size() != declarations.size())
    return false;
  for (std::size_t i = 0; i < declarations.size(); ++i) {
    const auto& input = bindings.inputs[values_[i].binding_index];
    if (input.name != declarations[i].name ||
        !execution_internal::ResultWindowAccess::same_view(sources_[i],
                                                           input.result))
      return false;
  }
  out->values = values_;
  out->program = &plan.program();
  out->bindings = &bindings;
  return true;
}
void HostInputCache::remember(const std::shared_ptr<const void>& plan_owner,
                              const ExecutionPlan& plan,
                              const ExecutionBindings& bindings,
                              const CheckedHostBindings& checked) {
  std::lock_guard<std::mutex> lock(mutex_);
  plan_owner_ = plan_owner;
  values_ = checked.values;
  sources_ = {};
  for (std::size_t i = 0; i < plan.input_declarations().size(); ++i)
    sources_[i] = bindings.inputs[values_[i].binding_index].result.weak();
}
Status CheckedHostBindings::charge_lookups(
    const ExecutionBindings& bindings) const {
  for (std::size_t i = 0; i < program->inputs.size(); ++i) {
    const auto& source = bindings.inputs[values[i].binding_index].result;
    for (auto id : program->values[program->inputs[i]].tiles) {
      const auto& t = program->tiles[id];
      auto status =
          execution_internal::ResultWindowAccess::charge_binding_lookup(
              source, program->layouts[t.layout].rank);
      if (!status.ok())
        return status;
    }
  }
  return {};
}
Status validate_bindings(const ExecutionPlan& plan,
                         const ExecutionBindings& bindings,
                         const ResourceBudget& budget,
                         CheckedHostBindings* receipt) {
  const auto& declarations = plan.input_declarations();
  const auto& program = plan.program();
  if (bindings.inputs.size() != declarations.size())
    return {ErrorCode::InvalidArgument, "binding count mismatch"};
  const bool declaration_order = std::equal(
      bindings.inputs.begin(), bindings.inputs.end(), declarations.begin(),
      [](const auto& binding, const auto& declaration) {
        return binding.name == declaration.name;
      });
  BindingScratch scratch(budget);
  alignas(std::max_align_t) std::byte local[512];
  std::pmr::monotonic_buffer_resource nodes(local, sizeof(local), &scratch);
  std::pmr::map<std::string_view, const ExecutionBinding*> names(&nodes);
  for (const auto& input : bindings.inputs) {
    if (!input.result.valid() ||
        (!declaration_order && !names.emplace(input.name, &input).second))
      return {ErrorCode::InvalidArgument, "invalid or duplicate input binding"};
  }
  std::pmr::unordered_set<const void*> direct_owners(&nodes);
  std::pmr::set<const void*> ordered_owners(&nodes);
  const auto insert_owner = [&](const void* owner) {
    if (!ordered_owners.empty())
      return ordered_owners.insert(owner).second;
    // Grow with validated input, and keep collision-heavy address patterns
    // from turning the remaining validation into quadratic work.
    if (!direct_owners.empty() &&
        direct_owners.bucket_size(direct_owners.bucket(owner)) >= 16) {
      if (direct_owners.find(owner) != direct_owners.end())
        return false;
      ordered_owners.insert(direct_owners.begin(), direct_owners.end());
      direct_owners.clear();
      return ordered_owners.insert(owner).second;
    }
    return direct_owners.insert(owner).second;
  };
  bool indexed_only = receipt != nullptr;
  for (unsigned i = 0; i < declarations.size(); ++i) {
    const auto* bound = &bindings.inputs[i];
    if (!declaration_order) {
      auto pos = names.find(declarations[i].name);
      if (pos == names.end())
        return {ErrorCode::InvalidArgument, "missing input binding"};
      bound = pos->second;
    }
    const auto& result = bound->result;
    if (!result.schema().same_schema(*declarations[i].result_schema))
      return {ErrorCode::TypeMismatch, "input schema mismatch"};
    auto descriptor = result.descriptor();
    if (!descriptor.ok())
      return descriptor.status();
    using Window = execution_internal::ResultWindowAccess;
    const auto& value = program.values[program.inputs[i]];
    const bool direct =
        value.input_layout == physical::InputLayout::DirectTiles;
    std::array<Window::SealedMember, 16> directories{};
    if (receipt && direct) {
      indexed_only &= descriptor.value().sealed();
      for (unsigned m = 0; m < descriptor.value().tensor_count(); ++m)
        directories[m] = Window::sealed_member(result, descriptor.value(), m);
    }
    std::array<std::uint64_t, 16> samples{};
    bool whole = true;
    for (auto id : value.tiles) {
      const auto& t = program.tiles[id];
      const auto& layout = program.layouts[t.layout];
      const auto& grid = plan.input_tile_grids()[i][t.member];
      const TensorSpan* host_span = nullptr;
      if (t.domain == physical::Domain::Host && directories[t.member].count)
        host_span = directories[t.member].match(t.tile_index, grid);
      Region requested;
      if (host_span) {
        const auto status = Window::charge_binding_lookup(result, grid.rank());
        if (!status.ok())
          return status;
      } else {
        auto region = grid.region(t.tile_index);
        if (!region.ok())
          return region.status();
        requested = region.take_value();
      }
      const auto& region = host_span ? host_span->region() : requested;
      std::uint64_t base = 0;
      auto validate = [&](const auto& span, uint64_t bytes,
                          const uint8_t* base_address) {
        for (unsigned axis = 0; axis < layout.rank; ++axis)
          if (layout.shape[axis] > 1 &&
              span.layout().byte_strides[axis] != layout.strides[axis])
            return Status{ErrorCode::TypeMismatch,
                          "input stride differs from compiled view"};
        auto start = span.byte_address(layout.origin.data(), layout.rank);
        if (!start.ok())
          return start.status();
        if (start.value() < layout.byte_offset)
          return Status{ErrorCode::TypeMismatch, "input view origin mismatch"};
        const auto offset = start.value() - layout.byte_offset;
        auto alignment =
            base_address && direct
                ? std::max<uint64_t>(t.alignment, host_page_alignment())
                : t.alignment;
        if (offset > bytes || t.bytes > bytes - offset ||
            (reinterpret_cast<uintptr_t>(base_address) + offset) % alignment)
          return Status{ErrorCode::TypeMismatch,
                        "input allocation cannot bind compiled tile"};
        if (direct && !insert_owner(span.storage().get()))
          return Status{ErrorCode::TypeMismatch, "aliased DirectTiles input"};
        base = offset;
        return Status{};
      };
      Status checked;
      if (t.domain == physical::Domain::Device) {
        auto span = data_internal::ResultDeviceAccess::acquire(
            result, descriptor.value(), t.member, region);
        if (!span.ok())
          return span.status();
        checked =
            validate(span.value(), span.value().storage()->size(), nullptr);
      } else {
        bool indexed = host_span != nullptr;
        TensorSpan acquired;
        if (!host_span) {
          auto span = Window::binding_span(result, descriptor.value(), t.member,
                                           t.tile_index, region,
                                           receipt ? &indexed : nullptr);
          if (!span.ok())
            return span.status();
          acquired = span.take_value();
          host_span = &acquired;
        }
        indexed_only &= indexed;
        const auto& storage = *host_span->storage();
        if (t.domain == physical::Domain::Shared && !storage.native_handle())
          return {ErrorCode::TypeMismatch,
                  "shared tile requires native backing"};
        checked = validate(*host_span, storage.bytes().size(),
                           storage.bytes().data());
        if (receipt && checked.ok()) {
          indexed_only &= base == 0;
          auto count = region.element_count();
          if (!count.ok() ||
              !core_internal::checked_add(samples[t.member], count.value(),
                                          &samples[t.member]))
            whole = false;
        }
      }
      if (!checked.ok())
        return checked;
    }
    if (receipt) {
      for (unsigned m = 0; m < descriptor.value().tensor_count(); ++m) {
        auto count = descriptor.value().tensor_coverage(m).element_count();
        if (!count.ok() || count.value() != samples[m])
          whole = false;
      }
      receipt->values[i] = {
          static_cast<std::size_t>(bound - bindings.inputs.data()), whole};
    }
  }
  if (indexed_only) {
    receipt->program = &program;
    receipt->bindings = &bindings;
  }
  return {};
}
namespace {
Status validate_coverage(const ResultRef& result, const SchemaTemplate& schema,
                         const std::vector<TileGrid>& grids,
                         const TileRequest& request) {
  if (!result.valid())
    return {ErrorCode::InvalidArgument, "missing executor result"};
  if (!result.schema().same_schema(schema))
    return {ErrorCode::TypeMismatch, "executor return schema mismatch"};
  auto descriptor = result.descriptor();
  if (!descriptor.ok())
    return descriptor.status();
  for (std::size_t member = 0; member < grids.size(); ++member) {
    const auto found = request.members.find(member);
    const auto& actual = descriptor.value().tensor_coverage(member);
    if (found == request.members.end() || found->second.empty()) {
      if (actual.empty())
        continue;
    } else if (found->second.intervals().size() == 1 &&
               found->second.intervals().front().begin == 0 &&
               found->second.intervals().front().end ==
                   grids[member].tile_count()) {
      // ResultRef guarantees the descriptor domain matches its sealed schema.
      // Full member coverage has one canonical box spanning every axis.
      if (actual.boxes().size() == 1) {
        const auto& dims = actual.boxes().front().dimensions();
        if (dims.size() == actual.shape().size() &&
            std::equal(dims.begin(), dims.end(), actual.shape().begin(),
                       [](const auto& dimension, auto size) {
                         return !dimension.offset && dimension.extent == size;
                       }))
          continue;
      }
    } else {
      auto wanted = grids[member].coverage(found->second);
      if (!wanted.ok())
        return wanted.status();
      if (wanted.value() == actual)
        continue;
    }
    return {ErrorCode::InvalidArgument,
            "executor result differs from compiled coverage"};
  }
  return {};
}
}  // namespace

Status validate_exports(const ExecutionPlan& plan, const CallRecord& record) {
  const auto& program = plan.program();
  const auto& expected = program.calls[record.call].returns;
  if (record.values.size() != expected.size())
    return {ErrorCode::InvalidArgument, "incorrect number of retired values"};
  for (const auto id : expected) {
    auto found = record.values.find(id);
    if (found == record.values.end())
      return {ErrorCode::InvalidArgument, "missing retired value"};
    const auto& value = program.values[id];
    const auto& schema = *program.schemas[value.schema];
    auto grids = TileGrid::members(schema, program.tile_extent);
    if (!grids.ok())
      return grids.status();
    auto selection = program_internal::request_from_value(program, id);
    if (!selection.ok())
      return selection.status();
    auto status = validate_coverage(found->second, schema, grids.value(),
                                    selection.value());
    if (!status.ok()) {
      if (status.code == ErrorCode::ResourceExhausted)
        return status;
      return {ErrorCode::InvalidArgument,
              "retired value does not match its compiled export"};
    }
  }
  return {};
}
Status validate_results(const ExecutionPlan& plan,
                        const ExecutionResult& result) {
  if (plan.outputs().size() != result.results.size())
    return {ErrorCode::InvalidArgument, "incomplete executor returns"};
  for (const auto& output : plan.outputs()) {
    auto found = result.results.find(output.first);
    if (found == result.results.end())
      return {ErrorCode::InvalidArgument, "missing executor result"};
    const auto& declaration = plan.output(output.first);
    auto status = validate_coverage(found->second, *declaration.result_schema,
                                    declaration.tile_grids,
                                    plan.output_requests().at(output.first));
    if (!status.ok())
      return status;
  }
  return {};
}
}  // namespace ps::executor_sdk
