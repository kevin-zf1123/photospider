#include "psx/options.hpp"

#include <string>
#include <utility>

#include "common/file_io.hpp"

namespace ps::tools::psx {
Invocation parse_options(int argc, char** argv, bool* json_diagnostics) {
  auto parsed = parse_arguments(argc, argv, json_diagnostics,
                                {"--plan-summary", "--measure"},
                                {"--bindings",
                                 "--threads",
                                 "--parallelism",
                                 "--max-live-bytes",
                                 "--max-work",
                                 "--max-stages",
                                 "--max-metadata-bytes",
                                 "--max-host-bytes",
                                 "--export-buffer-bytes",
                                 "--executor",
                                 "--save-selected-plan",
                                 "--compiled-output",
                                 "--callers",
                                 "--arrival-us",
                                 "--outstanding",
                                 "--repetitions",
                                 "--trace-events",
                                 "--warmup",
                                 "--cache-bytes",
                                 "--cache-every",
                                 "--cache-order",
                                 "--prepare-every",
                                 "--tile-cache-bytes",
                                 "--release-cache-every"},
                                {"--load-executor"});
  Invocation o;
  static_cast<CommonOptions&>(o) = std::move(parsed.common);
  for (const auto& item : parsed.repeated)
    o.executor_modules.push_back(item.second);
  require_input(
      o, o.has("--help") || o.has("--version") || o.has("--list-operations"));
  if (o.has("--save-selected-plan") &&
      (!o.has("--check") || o.get("--save-selected-plan") == "-" ||
       o.get("--executor", "physical") != "physical"))
    throw ToolError(
        "--save-selected-plan requires a file and --check with physical", 2);
  if (o.has("--compiled-output") &&
      o.get("--executor") != "well-I-actually-compiled-it")
    throw ToolError(
        "--compiled-output requires --executor well-I-actually-compiled-it", 2);
  const auto callers = positive_count(o, "--callers", 1);
  if (callers > 64 || positive_count(o, "--outstanding", 4) > 64 ||
      unsigned_number(o.get("--arrival-us", "0"), "--arrival-us") > 10000000 ||
      (callers > 1 && positive_count(o, "--repetitions", 1) > 100000))
    throw ToolError("caller schedule exceeds supported bounds", 2);
  if (callers == 1 && (o.has("--outstanding") || o.has("--arrival-us")))
    throw ToolError("arrival schedule requires at least two callers", 2);
  if (o.has("--tile-cache-bytes"))
    o.context.tile_cache_bytes =
        unsigned_number(o.get("--tile-cache-bytes"), "--tile-cache-bytes");
  for (const char* name :
       {"--cache-every", "--prepare-every", "--release-cache-every"})
    if (o.has(name))
      positive_count(o, name, 1);
  if (o.has("--cache-bytes") &&
      unsigned_number(o.get("--cache-bytes"), "--cache-bytes") > (1ULL << 30))
    throw ToolError("--cache-bytes exceeds 1 GiB", 2);
  const auto order = o.get("--cache-order", "sequential");
  if (order != "sequential" && order != "permuted")
    throw ToolError("cache order must be sequential or permuted", 2);
  if (o.has("--trace-events")) {
    const auto n = positive_count(o, "--trace-events", 0);
    if (n > 1000000)
      throw ToolError("--trace-events exceeds 1000000 records", 2);
    o.execution.trace_capacity = n;
  }
  if (o.has("--warmup") &&
      unsigned_number(o.get("--warmup"), "--warmup") > 1000000)
    throw ToolError("--warmup exceeds 1000000 runs", 2);
  if (o.has("--repetitions"))
    positive_count(o, "--repetitions", 1);
  if (o.has("--check") && o.has("-o"))
    throw ToolError("--check conflicts with output options", 2);
  if (o.output == "-")
    throw ToolError("psx requires a result directory", 2);
  o.context.cpu_workers = positive_count(o, "--threads", 0);
  o.execution.maximum_parallelism = positive_count(o, "--parallelism", 0);
  if (o.context.cpu_workers > 4096 || o.execution.maximum_parallelism > 4096)
    throw ToolError("--threads and --parallelism must be in [1,4096]", 2);
  for (const auto& limit :
       std::initializer_list<std::pair<const char*, ResourceKind>>{
           {"--max-host-bytes", ResourceKind::Host},
           {"--max-metadata-bytes", ResourceKind::Metadata}}) {
    if (o.has(limit.first)) {
      if (!o.context.managed_resources)
        o.context.managed_resources.emplace();
      o.context.managed_resources->capacity[limit.second] =
          unsigned_number(o.get(limit.first), limit.first);
    }
  }
  if (o.has("--max-live-bytes"))
    o.context.maximum_live_bytes =
        unsigned_number(o.get("--max-live-bytes"), "--max-live-bytes");
  if (!o.context.maximum_live_bytes)
    throw ToolError("--max-live-bytes must be positive", 2);
  if (o.has("--export-buffer-bytes")) {
    o.export_buffer_bytes = unsigned_number(o.get("--export-buffer-bytes"),
                                            "--export-buffer-bytes");
    if (!o.export_buffer_bytes)
      throw ToolError("--export-buffer-bytes must be positive", 2);
  }
  if (o.has("--max-work")) {
    o.execution.maximum_work =
        unsigned_number(o.get("--max-work"), "--max-work");
    if (!o.execution.maximum_work)
      throw ToolError("--max-work must be positive", 2);
  }
  if (o.has("--max-stages"))
    o.execution.maximum_refinement_stages =
        unsigned_number(o.get("--max-stages"), "--max-stages");
  if (o.has("--outputs"))
    output_names(o.get("--outputs"));
  return o;
}
std::string output_path(const Invocation& o) {
  if (!o.output.empty())
    return o.output;
  if (o.input == "-")
    throw ToolError("stdin requires explicit -o", 2);
  return fs::path(o.input).stem().string() + ".results";
}
}  // namespace ps::tools::psx
