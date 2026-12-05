#include "psx/driver.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <map>
#include <memory>
#include <numeric>
#include <random>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "common/codec.hpp"
#include "common/environment.hpp"
#include "common/json.hpp"
#include "common/process.hpp"
#include "photospider/compiler/artifact.hpp"
#include "psx/bindings_io.hpp"
#include "psx/callers.hpp"
#include "psx/compiled.hpp"
#include "psx/options.hpp"
#include "psx/result_export.hpp"
#include "sdk/operation/operation_module.hpp"

namespace ps::tools::psx {
namespace {
using Clock = std::chrono::steady_clock;
thread_local const EmbeddedPlan* embedded = nullptr;
int execute(const Invocation& o,
            const std::shared_ptr<OperationRegistry>& operations, Files* files,
            Diagnostics* diagnostics) {
  diagnostics->stage = "resources";
  ResourceBudget resource_root;
  std::optional<std::string> child_stdin;
  const bool compiling =
      !embedded && o.get("--executor") == "well-I-actually-compiled-it";
  if (compiling && o.get("--resources") == "-")
    child_stdin = files->read("-");
  auto resources = read_resources(o.get("--resources"), files, resource_root,
                                  child_stdin ? &*child_stdin : nullptr);
  diagnostics->stage = "plan-load";
  auto started = Clock::now();
  auto plan = take(CompilerArtifact::import_plan(
      operations,
      embedded ? std::string(embedded->artifact) : files->read(o.input),
      resources));
  if (o.has("--requests")) {
    plan = take(plan.select_outputs(read_requests(o.get("--requests"), files)));
  } else if (o.has("--outputs")) {
    std::map<std::string, TileRequest> requests;
    for (const auto& name : output_names(o.get("--outputs"))) {
      auto found = plan.output_requests().find(name);
      if (found == plan.output_requests().end())
        throw ToolError("unknown compiled output: " + name);
      requests.emplace(name, found->second);
    }
    plan = take(plan.select_outputs(requests));
  }
  diagnostics->timing("plan load", started);
  if (o.has("--plan-summary") &&
      (!o.has("--executor") ||
       o.get("--executor") != "well-I-actually-compiled-it")) {
    JsonWriter writer;
    auto* summary = writer.object();
    const auto& p = plan.program();
    std::uint64_t reads = 0, edges = 0, copies = 0;
    for (const auto& task : p.tasks) {
      reads += task.reads.size();
      edges += task.predecessors.size();
      copies += task.kind == physical::TaskKind::Copy;
    }
    writer.put(summary, "plan_digest", writer.str(plan.digest().value));
    writer.put(summary, "tasks",
               writer.integer(static_cast<std::uint64_t>(p.tasks.size())));
    writer.put(summary, "edges", writer.integer(edges));
    writer.put(summary, "read_views", writer.integer(reads));
    writer.put(summary, "copies", writer.integer(copies));
    auto* outputs = writer.array();
    for (const auto& entry : plan.output_requests())
      writer.push(outputs, writer.str(entry.first));
    writer.put(summary, "outputs", outputs);
    auto* placements = writer.array();
    using PlacementKey = std::tuple<physical::Backend, physical::Domain,
                                    std::string, std::string>;
    std::map<PlacementKey, std::uint64_t> counts;
    for (const auto& task : p.tasks) {
      const auto& loc = p.placements[task.placement];
      ++counts[{loc.backend, loc.domain, loc.profile, loc.queue}];
    }
    for (const auto& [key, count] : counts) {
      const auto& [backend, domain, profile, queue] = key;
      auto* item = writer.object();
      writer.put(item, "backend",
                 writer.integer(static_cast<std::uint64_t>(backend)));
      writer.put(item, "domain",
                 writer.integer(static_cast<std::uint64_t>(domain)));
      writer.put(item, "profile", writer.str(profile));
      writer.put(item, "queue", writer.str(queue));
      writer.put(item, "tasks", writer.integer(count));
      writer.push(placements, item);
    }
    writer.put(summary, "placements", placements);
    std::cout << writer.finish(summary) << '\n';
  }
  if (!embedded && o.get("--executor") == "well-I-actually-compiled-it") {
    if (!o.executor_modules.empty())
      throw ToolError("compiled executor fixes its runtime provider", 2);
    diagnostics->stage = "plan-compile";
    auto dest = o.get("--compiled-output",
                      fs::path(o.input).stem().string() + ".compiled");
    files->reserve(dest);
    if (!o.has("--check"))
      files->reserve(output_path(o));
    if (o.has("--bindings")) {
      const auto manifest = o.get("--bindings");
      auto data = files->read(manifest);
      JsonDocument doc(data);
      for (auto input : doc.root().at("inputs").array())
        for (auto tensor : input.at("tensors").array())
          files->protect(relative(manifest, tensor.at("path").text()));
      if (manifest == "-")
        child_stdin = std::move(data);
    }
    return compile_and_run(plan, o, dest,
                           child_stdin ? &*child_stdin : nullptr);
  }
  ExecutorRegistry providers;
  for (const auto& path : o.executor_modules) {
    files->protect(path);
    check(providers.load_plugin(path));
  }
  check(providers.add_physical());
  providers.freeze();
  ExecutionContext context(operations, o.context, providers,
                           o.get("--executor", "physical"));
  diagnostics->stage = "prepare";
  started = Clock::now();
  auto prepare_plan = [&](const ExecutionPlan& selected,
                          const execution_internal::CompiledPlanCode* code) {
    if (code)
      execution_internal::set_compiled_plan(&selected.program(), code);
    auto result = context.prepare(selected);
    if (code && !execution_internal::set_compiled_plan(nullptr, nullptr) &&
        result.ok())
      throw ToolError("generated Plan dispatch was not bound");
    return take(std::move(result));
  };
  auto prepare = [&] {
    return prepare_plan(plan, embedded ? embedded->code : nullptr);
  };
  auto prepared = prepare();
  std::optional<PreparedPlan> foreground;
  if (positive_count(o, "--callers", 1) > 1) {
    if (embedded && !embedded->foreground_code)
      throw ToolError("compile with --callers to include foreground ROI code",
                      2);
    foreground = prepare_plan(foreground_plan(plan),
                              embedded ? embedded->foreground_code : nullptr);
  }
  diagnostics->timing("prepare", started);
  diagnostics->stage = "bindings";
  started = Clock::now();
  ExecutionBindings bindings;
  if (!o.has("--check") || o.has("--bindings"))
    bindings = read_bindings(o.get("--bindings"), plan, files,
                             take(context.resource_budget()));
  diagnostics->timing("bindings", started);
  if (o.has("--check")) {
    if (o.has("--save-selected-plan")) {
      const auto path = o.get("--save-selected-plan");
      files->reserve(path);
      files->write(path, take(CompilerArtifact::export_plan(plan)));
    }
    return 0;
  }
  auto destination = output_path(o);
  files->reserve(destination);
  if (destination == "-" || fs::exists(destination))
    throw ToolError("result directory must be new", 4);
  auto options = o.execution;
  auto remaining_trace = options.trace_capacity;
  CancellationSource cancellation;
  std::atomic<bool> done{false};
  std::thread monitor([&] {
    while (!done.load()) {
      if (interruption_requested())
        cancellation.cancel();
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  });
  struct Join {
    std::atomic<bool>& done;
    std::thread& thread;
    ~Join() {
      done = true;
      thread.join();
    }
  } join{done, monitor};
  diagnostics->stage = "execution";
  started = Clock::now();
  ExecutionResult result;
  const auto repetitions = positive_count(o, "--repetitions", 1);
  const auto warmup =
      o.has("--warmup") ? unsigned_number(o.get("--warmup"), "--warmup") : 0;
  const auto scan_bytes =
      unsigned_number(o.get("--cache-bytes", "0"), "--cache-bytes");
  const auto frequency = positive_count(o, "--cache-every", 1);
  const auto prepare_period = positive_count(o, "--prepare-every", 0);
  const auto release_period = positive_count(o, "--release-cache-every", 0);
  std::vector<std::uint8_t> scan(scan_bytes);
  std::vector<std::uint32_t> order;
  if (scan_bytes && o.get("--cache-order") == "permuted") {
    order.resize((scan_bytes + 63) / 64);
    std::iota(order.begin(), order.end(), 0);
    std::mt19937 engine(1);
    std::shuffle(order.begin(), order.end(), engine);
  }
  for (std::uint64_t i = 0; i < warmup + repetitions; ++i) {
    result = {};
    if (i && prepare_period && i % prepare_period == 0)
      prepared = prepare();
    if (i && release_period && i % release_period == 0)
      context.release_cached_tiles();
    if (scan_bytes && i % frequency == 0) {
      volatile std::uint8_t* bytes = scan.data();
      if (order.empty()) {
        for (std::size_t k = 0; k < scan.size(); k += 64)
          ++bytes[k];
      } else {
        for (auto k : order)
          ++bytes[static_cast<std::size_t>(k) * 64];
      }
    }
    auto inputs = !foreground && i + 1 == warmup + repetitions
                      ? std::move(bindings)
                      : bindings;
    started = Clock::now();
    options.trace_capacity = remaining_trace;
    auto run = take(context.submit(prepared, std::move(inputs),
                                   cancellation.token(), options));
    auto outcome = run.join();
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                             Clock::now() - started)
                             .count();
    diagnostics->timing(
        i == 0 ? "execution"
               : (i < warmup ? "warmup submit join" : "reused submit join"),
        started);
    if (o.has("--measure") || o.has("--trace-events")) {
      auto obs = run.observation();
      const auto counters = obs.snapshot();
      JsonWriter w;
      auto* rec = w.object();
      auto put = [&](const char* name, std::uint64_t value) {
        w.put(rec, name, w.integer(value));
      };
      put("repetition", i);
      put("cache_working_set_bytes", i % frequency == 0 ? scan_bytes : 0);
      put("elapsed_ns", elapsed);
      put("completed_tasks", counters.completed_tasks);
      put("submitted_tasks", counters.submitted_tasks);
      put("work", counters.issued_work.work);
      put("retired_calls", counters.retired_calls);
      put("allocations", counters.allocation_count);
      put("peak_host_bytes", counters.memory.peak_live_bytes_by_domain[0]);
      put("dropped_task_timings",
          o.execution.trace_capacity && !options.trace_capacity
              ? counters.submitted_tasks
              : counters.dropped_task_timings);
      w.put(rec, "warmup", w.boolean(i < warmup));
      w.put(rec, "completed", w.boolean(outcome.ok()));
      diagnostics->event("remark", "PS-RUN", w.finish(rec));
      if (options.trace_capacity) {
        std::vector<ExecutionTaskTiming> tasks(std::min<std::uint64_t>(
            options.trace_capacity, counters.submitted_tasks));
        auto n = obs.copy_task_timings(tasks.data(), tasks.size());
        remaining_trace -= static_cast<std::uint32_t>(n);
        std::map<std::pair<std::uint64_t, physical::Id>, std::uint64_t>
            completed;
        for (std::size_t k = 0; k < n; ++k)
          completed[{tasks[k].activation, tasks[k].task}] =
              tasks[k].completion_ns;
        std::uint64_t verified_edges = 0;
        for (std::size_t k = 0; k < n; ++k) {
          const auto& t = tasks[k];
          if (t.task >= plan.program().tasks.size())
            throw ToolError("invalid observed task index");
          for (auto predecessor : plan.program().tasks[t.task].predecessors) {
            auto found = completed.find({t.activation, predecessor});
            if (found == completed.end())
              continue;
            if (found->second > t.submit_ns)
              throw ToolError(
                  "observed task issued before predecessor completion");
            ++verified_edges;
          }
          JsonWriter events;
          auto* event = events.object();
          auto field = [&](const char* name, std::uint64_t value) {
            events.put(event, name, events.integer(value));
          };
          field("repetition", i);
          field("activation", t.activation);
          field("task", t.task);
          field("call", t.call);
          field("ready_ns", t.ready_ns);
          field("submit_ns", t.submit_ns);
          field("completion_ns", t.completion_ns);
          field("host_epoch_ns", counters.host_epoch_ns);
          field("backend", static_cast<std::uint32_t>(t.backend));
          diagnostics->event("remark", "PS-TASK", events.finish(event));
        }
        diagnostics->event("remark", "PS-ORDER",
                           std::to_string(verified_edges));
      }
    }
    result = take(std::move(outcome));
  }
  if (foreground)
    run_callers(o, context, prepared, *foreground, bindings,
                cancellation.token(), diagnostics);
  diagnostics->stage = "result-export";
  started = Clock::now();
  export_results(plan, result, destination, *files, cancellation.token(),
                 take(context.resource_budget()), o.export_buffer_bytes);
  diagnostics->timing("result export", started);
  return 0;
}
}  // namespace
int run(int argc, char** argv, Diagnostics* diagnostics) {
  auto o = parse_options(argc, argv, &diagnostics->json);
  configure_diagnostics(o, diagnostics);
  if (o.has("--help")) {
    std::cout << "psx <plan.psxp|-> [options]\n";
    print_common_help();
    std::cout
        << "psx options:\n"
           "  --load-executor PATH --executor NAME\n"
           "  --compiled-output PATH --repetitions N --warmup N\n"
           "  --plan-summary --measure --trace-events N\n"
           "  --check --save-selected-plan PATH\n"
           "  --callers N --arrival-us N --outstanding N\n"
           "  --cache-bytes N --cache-every N --cache-order "
           "sequential|permuted\n"
           "  --tile-cache-bytes N --release-cache-every N --prepare-every N\n"
           "  --max-host-bytes N --max-metadata-bytes N\n"
           "  --bindings FILE --threads N --parallelism N\n"
           "  --max-live-bytes N --max-work N --max-stages N\n"
           "  --export-buffer-bytes N: temporary output buffer (default 8 "
           "MiB)\n"
           "  --max-work: positive per-Run coordinator + v9 numerical work\n"
           "  --max-stages: per-Run refinement attempts; zero is allowed\n";
    return 0;
  }
  if (o.has("--version")) {
    print_version("psx");
    return 0;
  }
  Files files;
  diagnostics->stage = "contracts";
  auto started = std::chrono::steady_clock::now();
  if (embedded) {
    if (!o.executor_modules.empty())
      throw ToolError("embedded Plan fixes its runtime provider", 2);
    for (auto option : {"--requests", "--outputs", "--executor",
                        "--compiled-output", "--save-selected-plan"})
      if (o.has(option))
        throw ToolError(std::string("embedded Plan fixes ") + option, 2);
    if (!o.libraries.empty())
      throw ToolError("embedded Plan fixes operation modules", 2);
    for (std::size_t i = 0; i < embedded->library_count; ++i) {
      if (file_digest(embedded->libraries[i]) != embedded->library_hashes[i])
        throw ToolError("compiled operation module identity changed: " +
                        std::string(embedded->libraries[i]));
      o.libraries.push_back(embedded->libraries[i]);
    }
  }
  auto registry = load_operations(
      o.libraries, &files, [](OperationRegistry& registry) -> Status {
        if (!embedded)
          return {};
        for (auto entry = embedded->static_modules; *entry; ++entry) {
          const auto* api = (*entry)();
          if (!api || api->struct_size != sizeof(*api) ||
              api->abi_version != 10 || !api->destroy)
            return {ErrorCode::TypeMismatch,
                    "invalid compiled operation module"};
          std::shared_ptr<void> owner(api->context, api->destroy);
          auto imported = plugin_internal::import_operation_module(api, owner);
          if (!imported.ok())
            return imported.status();
          for (auto& definition : imported.value().operations) {
            auto status = registry.register_operation(std::move(definition));
            if (!status.ok())
              return status;
          }
          for (auto& mapper : imported.value().mappers) {
            auto status = registry.register_mapper(std::move(mapper));
            if (!status.ok())
              return status;
          }
        }
        return {};
      });
  diagnostics->timing("contracts", started);
  if (o.has("--list-operations")) {
    list_operations(*registry);
    return 0;
  }
  return execute(o, registry, &files, diagnostics);
}
int compiled_main(int argc, char** argv, const EmbeddedPlan& plan) {
  embedded = &plan;
  std::vector<char*> args(argv, argv + argc);
  char name[] = "embedded.psxp";
  args.insert(args.begin() + 1, name);
  args.push_back(nullptr);
  int result = run_cli(argc + 1, args.data(), run);
  embedded = nullptr;
  return result;
}
}  // namespace ps::tools::psx
