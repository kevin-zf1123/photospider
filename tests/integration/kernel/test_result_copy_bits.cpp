#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <memory>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "support/kernel_registry_fixture.hpp"
#include "support/multi_output_result_fixture.hpp"
#include "support/test_support.hpp"

namespace {
using namespace ps;  // NOLINT(build/namespaces)
using multi_result::check;
using multi_result::take;
int copy_bits(ElementType type, unsigned profile,
              const ExecutorRegistry& providers, const char* provider) {
  const auto width = TensorSpan::element_size(type);
  const std::uint64_t offset = profile == 1 ? 2 * width : profile == 3 ? 1 : 0;
  const auto stride = profile == 1   ? -static_cast<std::int64_t>(width)
                      : profile == 2 ? 0
                                     : static_cast<std::int64_t>(width);
  const auto bytes = profile == 2 ? width : 3 * width + (profile == 3);
  std::vector<std::uint8_t> storage(bytes), expected(3 * width);
  const std::array<std::uint64_t, 3> words{
      UINT64_C(0),
      width == 8   ? UINT64_C(0x8000000000000000)
      : width == 4 ? UINT64_C(0x80000000)
                   : 128,
      width == 8   ? UINT64_C(0x7ff8000000000042)
      : width == 4 ? UINT64_C(0x7fc00042)
                   : 255};
  for (unsigned i = 0; i < 3; ++i) {
    const auto source = profile == 1   ? (2 - i) * width
                        : profile == 2 ? 0
                                       : i * width + (profile == 3);
    const auto& word = words[profile == 2 ? 2 : i];
    std::memcpy(storage.data() + source, &word, width);
    std::memcpy(expected.data() + i * width, &word, width);
  }
  auto schema = multi_result::schema(type, {3});
  schema.tensors[0].atomic_trailing_axes = 1;
  ResourceBudget source_root;
  auto source_builder = take(ResultBuilder::start(source_root, schema, "bits"));
  auto backing = take(source_root.allocator().allocate(bytes));
  std::memcpy(backing.data(), storage.data(), bytes);
  check(source_builder.publish_tensor(0, Region::whole({3}), {offset, {stride}},
                                      std::move(backing).freeze()));
  auto source = take(source_builder.seal());
  source_builder = {};
  auto registry = ps::test::kernel_registry();
  auto planners = std::make_shared<PlannerRegistry>();
  const auto defaults = make_default_planner_registry();
  const auto lower = defaults->find("static-tiles")->plan;
  check(planners->add({"source-layout", "1", "Explicit affine input layout",
                       [=](const ValidatedIR& ir, PlanBuilder& builder,
                           const PlanningOptions& options) {
                         auto status = lower(ir, builder, options);
                         if (!status.ok())
                           return status;
                         auto& program = builder.program();
                         for (auto input : program.inputs)
                           for (auto ti : program.values[input].tiles) {
                             auto& tile = program.tiles[ti];
                             auto layout = program.layouts[tile.layout];
                             layout.strides[0] = stride;
                             layout.byte_offset = offset;
                             tile.layout = static_cast<physical::Id>(
                                 program.layouts.size());
                             program.layouts.push_back(layout);
                             tile.bytes = bytes;
                             for (auto& task : program.tasks)
                               for (auto& read : task.reads)
                                 if (read.tile == ti)
                                   read.layout = tile.layout;
                           }
                         return physical::finalize_program(&program);
                       }}));
  planners->freeze();
  WorkflowDocument document;
  document.inputs = {multi_result::declaration(1, "input", schema)};
  document.nodes = {{1, "core.identity", {WorkflowInputReference{1}}, {}}};
  document.outputs = {{"output", 1, "value"}};
  GraphContext graph(document);
  PlanningOptions options;
  options.planner = "source-layout";
  auto plan = take(Compiler(registry, {}, planners).compile(graph, options))
                  .plan.value();
  auto encoded = take(CompilerArtifact::export_plan(plan));
  plan = take(CompilerArtifact::import_plan(registry, encoded));
  ResultRef retained;
  ResourceBudget destination_root;
  {
    ExecutionContext context(registry, {}, providers, provider);
    destination_root = take(context.resource_budget());
    auto prepared = take(context.prepare(plan));
    for (unsigned repeat = 0; repeat < 2; ++repeat) {
      auto submitted = take(context.submit(prepared, {{{"input", source}}}));
      auto result = take(submitted.join());
      const auto& output = result.results.at("output");
      PS_CHECK(output.schema().same_schema(schema));
      PS_CHECK(output.object_id() != source.object_id());
      auto input = take(source.acquire_tensor(take(source.descriptor()), 0,
                                              Region::whole({3})));
      auto copied = take(output.acquire_tensor(take(output.descriptor()), 0,
                                               Region::whole({3})));
      PS_CHECK(take(input.row_run({0})).data != take(copied.row_run({0})).data);
      if (retained.valid())
        PS_CHECK(retained.object_id() != output.object_id());
      retained = output;
    }
  }
  source = {};
  PS_CHECK(source_root.statistics().live[ResourceKind::Payload] == 0);
  auto facts = take(retained.descriptor());
  std::vector<std::uint8_t> observed(3 * width);
  for (unsigned i = 0; i < 3; ++i)
    check(retained.read_tensor(facts, 0, {i}, observed.data() + i * width,
                               width));
  PS_CHECK(observed == expected);
  PS_CHECK(destination_root.statistics().live[ResourceKind::Payload] ==
           3 * width);
  retained = {};
  PS_CHECK(destination_root.statistics().live[ResourceKind::Payload] == 0);
  return 0;
}
int padded_spatial_copy(const ExecutorRegistry& providers,
                        const char* provider) {
  constexpr unsigned extent = 2;
  auto schema = multi_result::schema(ElementType::UInt8, {3, 5});
  auto& layout = schema.tensors[0].layout;
  layout.spatial = true;
  layout.channel_axis.reset();
  auto registry = ps::test::kernel_registry();
  WorkflowDocument doc;
  doc.inputs = {multi_result::declaration(1, "input", schema)};
  doc.nodes = {{1, "core.identity", {WorkflowInputReference{1}}, {}}};
  doc.outputs = {{"out", 1, "value"}};
  GraphContext graph(doc);
  PlanningOptions planning;
  planning.tile_extent = extent;
  auto plan = take(Compiler(registry).compile(graph, planning)).plan.value();
  ExecutionContext context(registry, {}, providers, provider);
  auto builder = take(ResultBuilder::start(take(context.resource_budget()),
                                           schema, "pattern", {}, extent));
  const auto grid = take(TileGrid::from_schema(schema, extent));
  for (TileIndex i = 0; i < grid.tile_count(); ++i) {
    auto region = take(grid.region(i));
    check(builder.publish_tensor_kernel(0, region, [&](const auto& windows) {
      for (const auto& window : windows) {
        const auto& dims = window.region().dimensions();
        for (auto y = dims[0].offset; y < dims[0].offset + dims[0].extent;
             ++y) {
          auto row = take(window.row_run({y, dims[1].offset}));
          for (std::uint64_t x = 0; x < dims[1].extent; ++x)
            row.data[x] =
                static_cast<std::uint8_t>(7 * y + dims[1].offset + x + 1);
        }
      }
      return Status{};
    }));
  }
  auto input = take(builder.seal());
  auto prepared = take(context.prepare(plan));
  auto result =
      take(take(context.submit(prepared, {{{"input", input}}})).join());
  auto output = result.results.at("out");
  auto desc = take(output.descriptor());
  bool saw_padding = false;
  for (TileIndex i = 0; i < grid.tile_count(); ++i) {
    const auto region = take(grid.region(i));
    auto window = take(output.acquire_tensor(desc, 0, region));
    auto span = take(window.affine_view());
    const auto backing = span.storage()->bytes();
    std::vector<std::uint8_t> expected(backing.size(), 0);
    const auto& dims = region.dimensions();
    for (auto y = dims[0].offset; y < dims[0].offset + dims[0].extent; ++y)
      for (auto x = dims[1].offset; x < dims[1].offset + dims[1].extent; ++x)
        expected.at(take(span.byte_address({y, x}))) =
            static_cast<std::uint8_t>(7 * y + x + 1);
    saw_padding |= backing.size() > dims[0].extent * dims[1].extent;
    PS_CHECK(std::equal(expected.begin(), expected.end(), backing.begin()));
  }
  PS_CHECK(saw_padding);
  return 0;
}
int direct_input_return(const ExecutorRegistry& providers,
                        const char* provider) {
  auto registry = ps::test::kernel_registry();
  auto schema = std::make_shared<const SchemaTemplate>(
      multi_result::schema(ElementType::UInt8, {8}));
  IRProgram ir;
  ir.entry = 1;
  ir.input_declarations = {{1, "input", schema}};
  ir.input_bindings = {{1, 10}};
  ir.returns = {{"out", schema}};
  ir.blocks = {{1, {}, {}, IRReturn{{10}}}};
  Compiler compiler(registry);
  PlanningOptions options;
  options.tile_extent = 4;
  auto plan = take(compiler.plan(take(compiler.bind_ir(ir)), options));
  ExecutionContext context(registry, {}, providers, provider);
  auto full = take(context.prepare(plan));
  TileRequest one;
  one.members.emplace(0, take(TileSet::range(ResourceBudget{}, 1, 2)));
  auto partial =
      take(context.prepare(take(plan.select_outputs({{"out", one}}))));
  ResourceLimits limits;
  limits.capacity[ResourceKind::Metadata] = 256 * 1024;
  limits.cleanup = {};
  ResourceBudget source(limits);
  auto builder = take(ResultBuilder::start(source, *schema, "input", {}, 4));
  for (unsigned x : {0U, 4U}) {
    auto buffer = take(source.allocator().allocate(4));
    std::memset(buffer.data(), x + 1, 4);
    check(builder.publish_tensor(0, Region({{x, 4}}), {0, {1}, {x}},
                                 std::move(buffer).freeze()));
  }
  auto original = take(builder.seal());
  const auto source_metadata = source.statistics().live[ResourceKind::Metadata];
  for (unsigned i = 0; i < 2; ++i) {
    WeakResultRef weak;
    {
      auto run = take(context.submit(full, {{{"input", original}}}));
      auto returned = take(run.join()).results.at("out");
      PS_CHECK(returned.object_id() == original.object_id());
      weak = returned.weak();
      PS_CHECK(weak.lock().valid());
    }
    // join settles the Run before the coordinator releases its last local
    // RunState and the captured RET owner.
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (
        (weak.lock().valid() ||
         source.statistics().live[ResourceKind::Metadata] != source_metadata) &&
        std::chrono::steady_clock::now() < deadline)
      std::this_thread::yield();
    PS_CHECK(!weak.lock().valid() && original.valid() &&
             source.statistics().live[ResourceKind::Metadata] ==
                 source_metadata);
  }
  // A fresh capture on the source Root remains mandatory on a warm hit.
  {
    auto free = source.available_capacity()[ResourceKind::Metadata];
    auto bytes = free - ResourceBudget::lease_metadata_bytes();
    auto occupied = take(source.reserve(ResourceCapacity::host(bytes, bytes)));
    auto denied = context.submit(full, {{{"input", original}}});
    PS_CHECK(!denied.ok() &&
             denied.status().code == ErrorCode::ResourceExhausted);
  }
  auto returned =
      take(take(context.submit(partial, {{{"input", original}}})).join())
          .results.at("out");
  PS_CHECK(returned.object_id() != original.object_id());
  auto facts = take(returned.descriptor());
  std::uint8_t value = 0;
  check(returned.read_tensor(facts, 0, {5}, &value, 1));
  PS_CHECK(value == 5 && !returned.read_tensor(facts, 0, {0}, &value, 1).ok());
  return 0;
}
// A planner can select a smaller physical tile while the declaration still
// requires a larger input region. The first sealed tile covers only half.
int partial_declared_input(const ExecutorRegistry& providers,
                           const char* provider) {
  auto schema = multi_result::schema(ElementType::UInt8, {1, 128});
  schema.tensors[0].layout.spatial = true;
  schema.tensors[0].layout.channel_axis.reset();
  auto registry = ps::test::kernel_registry();
  auto planners = std::make_shared<PlannerRegistry>();
  const auto defaults = make_default_planner_registry();
  const auto lower = defaults->find("static-tiles")->plan;
  check(planners->add({"half-width", "1", "Select smaller physical tiles",
                       [lower](const ValidatedIR& ir, PlanBuilder& builder,
                               const PlanningOptions& options) {
                         auto physical = options;
                         physical.tile_extent = 64;
                         builder.program().tile_extent = physical.tile_extent;
                         return lower(ir, builder, physical);
                       }}));
  planners->freeze();
  WorkflowDocument doc;
  doc.inputs = {multi_result::declaration(1, "input", schema)};
  doc.nodes = {{1, "core.identity", {WorkflowInputReference{1}}, {}}};
  doc.outputs = {{"out", 1, "value"}};
  GraphContext graph(doc);
  PlanningOptions options;
  options.planner = "half-width";
  options.output_requests["out"].members[0] =
      take(TileSet::range(ResourceBudget{}, 0, 1));
  auto plan = take(Compiler(registry, {}, planners).compile(graph, options))
                  .plan.value();
  const auto& program = plan.program();
  const auto& tiles = program.values[program.inputs[0]].tiles;
  PS_CHECK(tiles.size() == 1 &&
           program.layouts[program.tiles[tiles[0]].layout].shape[1] == 64);
  PS_CHECK(plan.input_tile_grids()[0][0].tile_extent() == 128);
  ExecutionContext context(registry, {}, providers, provider);
  auto prepared = take(context.prepare(plan));
  auto builder =
      take(ResultBuilder::start(ResourceBudget{}, schema, "partial", {}, 64));
  auto grid = take(TileGrid::from_schema(schema, 64));
  auto region = take(grid.region(0));
  check(builder.publish_tensor_kernel(0, region,
                                      [](const auto&) { return Status{}; }));
  auto input = take(builder.seal());
  auto run = context.submit(prepared, {{{"input", input}}});
  PS_CHECK(!run.ok() && run.status().code == ErrorCode::NotFound);
  return 0;
}
int repeated_input_bindings(const ExecutorRegistry& providers,
                            const char* provider, bool module_preflight) {
  constexpr unsigned length = 64, extent = 2;
  auto schema = multi_result::schema(ElementType::UInt8, {length});
  auto registry = ps::test::kernel_registry();
  WorkflowDocument doc;
  doc.inputs = {multi_result::declaration(1, "left", schema),
                multi_result::declaration(2, "right", schema)};
  doc.nodes = {{1, "core.identity", {WorkflowInputReference{1}}, {}},
               {2, "core.identity", {WorkflowInputReference{2}}, {}}};
  doc.outputs = {{"a", 1, "value"}, {"b", 2, "value"}};
  GraphContext graph(doc);
  PlanningOptions planning;
  planning.tile_extent = extent;
  auto plan = take(Compiler(registry).compile(graph, planning)).plan.value();
  ExecutionContextConfig cfg;
  ResourceLimits limits;
  limits.capacity[ResourceKind::Referenced] = 2 * length;
  cfg.managed_resources = limits;
  ExecutionContext context(registry, cfg, providers, provider);
  auto destination = take(context.resource_budget());
  auto prepared = take(context.prepare(plan));
  ResourceBudget source;
  ResultRef prefix;
  auto make_source = [&](std::uint8_t byte, bool capture) {
    auto b = take(
        ResultBuilder::start(source, schema, "immutable-input", {}, extent));
    for (unsigned x = 0; x < length; x += extent) {
      auto buffer = take(source.allocator().allocate(extent));
      std::memset(buffer.data(), byte, extent);
      check(b.publish_tensor(0, Region({{x, extent}}), {0, {1}, {x}},
                             std::move(buffer).freeze()));
    }
    if (capture)
      prefix = take(b.reference().capture());
    return take(b.seal());
  };
  auto left = make_source(0x51, true), right = make_source(0xA4, false);
  auto run = [&](const ResultRef& a, const ResultRef& b,
                 bool reversed = false) {
    ExecutionBindings binding;
    if (reversed)
      binding.inputs = {{"right", b}, {"left", a}};
    else
      binding.inputs = {{"left", a}, {"right", b}};
    auto submitted = take(context.submit(prepared, std::move(binding)));
    auto result = take(submitted.join());
    std::array<std::uint8_t, 2> value{};
    for (unsigned i = 0; i < 2; ++i) {
      const auto& out = result.results.at(i ? "b" : "a");
      check(out.read_tensor(take(out.descriptor()), 0, {7}, &value[i], 1));
    }
    return value;
  };
  const std::array<std::uint8_t, 2> ab{0x51, 0xA4}, ba{0xA4, 0x51};
  const auto prepared_capacity = destination.statistics().live;
  const auto before = source.statistics().issued.work;
  PS_CHECK(run(left, right) == ab);
  const auto first_work = source.statistics().issued.work - before;
  PS_CHECK(first_work > 2 && run(left, right) == ab);
  PS_CHECK(source.statistics().issued.work - before == 2 * first_work);
  // Reuse lives inside the already charged Context. A populated index may
  // not crowd out a subsequent Run's required admission.
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (destination.statistics().live.values != prepared_capacity.values &&
         std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  PS_CHECK(destination.statistics().live.values == prepared_capacity.values);
  // A new preparation can reuse the Plan's receipt only for the same capture.
  prepared = take(context.prepare(plan));
  auto stale = context.submit(prepared, {{{"left", prefix}, {"right", right}}});
  PS_CHECK(!stale.ok() && stale.status().code == ErrorCode::NotFound);
  auto aliased = context.submit(prepared, {{{"left", left}, {"right", left}}});
  PS_CHECK(!aliased.ok() && aliased.status().code == ErrorCode::TypeMismatch);
  // Distinct uncached bindings require preflight owner storage. With its
  // metadata budget occupied validation fails before accepting the Run.
  for (const auto spare : {0U, 1024U, 2048U}) {
    const auto available =
        destination.available_capacity()[ResourceKind::Metadata];
    const auto bytes =
        available - ResourceBudget::lease_metadata_bytes() - spare;
    auto held = take(destination.reserve(ResourceCapacity::host(bytes, bytes)));
    const auto before_denial = source.statistics().issued.work;
    const auto before_destination = destination.statistics();
    auto denied =
        context.submit(prepared, {{{"left", right}, {"right", left}}});
    PS_CHECK(!denied.ok() &&
             denied.status().code == ErrorCode::ResourceExhausted);
    const auto partial_work = source.statistics().issued.work - before_denial;
    if (module_preflight)
      PS_CHECK(partial_work > 0 && (spare || partial_work < first_work / 2));
    else
      PS_CHECK(partial_work < first_work);
    if (partial_work < first_work / 2) {
      const auto after = destination.statistics();
      PS_CHECK(after.live.values == before_destination.live.values &&
               after.allocated_metadata_bytes ==
                   before_destination.allocated_metadata_bytes);
    }
  }
  PS_CHECK(run(right, left, true) == ba && run(left, right) == ab);
  // A warm geometry match still has to acquire the destination Root lease.
  {
    auto blocker = take(source.allocator().allocate(2 * length));
    auto lease = take(destination.reference(std::move(blocker).freeze()));
    auto denied =
        context.submit(prepared, {{{"left", left}, {"right", right}}});
    PS_CHECK(!denied.ok() &&
             denied.status().code == ErrorCode::ResourceExhausted);
  }
  PS_CHECK(run(left, right) == ab);
  auto worker = [&](bool swap) {
    for (unsigned n = 0; n < 8; ++n)
      if ((swap ? run(right, left) : run(left, right)) != (swap ? ba : ab))
        return false;
    return true;
  };
  auto concurrent = std::async(std::launch::async, worker, true);
  PS_CHECK(worker(false) && concurrent.get());
  PS_CHECK(run(left, right) == ab);
  // Leave enough work for every lookup except the last one. Prior successful
  // debits stay issued, and the rejected submission cannot publish results.
  const auto issued = source.statistics().issued.work;
  check(source.consume({UINT64_MAX - issued - (first_work - 2)}));
  auto exhausted =
      context.submit(prepared, {{{"left", left}, {"right", right}}});
  PS_CHECK(!exhausted.ok() &&
           exhausted.status().reason == FailureReason::WorkLimit);
  PS_CHECK(source.statistics().issued.work == UINT64_MAX);
  left = {};
  right = {};
  prefix = {};
  PS_CHECK(source.statistics().live[ResourceKind::Payload] == 0 &&
           destination.statistics().live[ResourceKind::Referenced] == 0);
  return 0;
}
}  // namespace
int main(int argc, char** argv) {
  ExecutorRegistry providers;
  const auto* name = "physical";
  if (argc == 2)
    check(providers.load_plugin(argv[1]));
  else
    check(providers.add_physical());
  providers.freeze();
  PS_CHECK(padded_spatial_copy(providers, name) == 0);
  PS_CHECK(partial_declared_input(providers, name) == 0);
  PS_CHECK(repeated_input_bindings(providers, name, argc == 2) == 0);
  PS_CHECK(direct_input_return(providers, name) == 0);
  for (auto type : {ElementType::UInt8, ElementType::Int64,
                    ElementType::Float32, ElementType::Float64})
    for (unsigned profile = 0; profile < 4; ++profile)
      PS_CHECK(copy_bits(type, profile, providers, name) == 0);
  return 0;
}
