#include "psx/callers.hpp"

#include <algorithm>
#include <chrono>
#include <deque>
#include <future>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "common/json.hpp"
#include "common/process.hpp"
namespace ps::tools::psx {
using Clock = std::chrono::steady_clock;
ExecutionPlan foreground_plan(const ExecutionPlan& plan) {
  auto requests = plan.output_requests();
  if (requests.empty())
    throw ToolError("contention requires a selected output");
  auto request = requests.begin()->second;
  if (request.members.empty() ||
      request.members.begin()->second.intervals().empty())
    throw ToolError("empty ROI source");
  const auto member = request.members.begin()->first;
  const auto start = request.members.begin()->second.intervals().front().begin;
  request.members.clear();
  request.members[member] =
      take(TileSet::range(ResourceBudget{}, start, start + 1));
  return take(plan.select_outputs({{requests.begin()->first, request}}));
}
void run_callers(const Invocation& o, ExecutionContext& context,
                 const PreparedPlan& full, const PreparedPlan& roi,
                 const ExecutionBindings& inputs,
                 const CancellationToken& token, Diagnostics* diagnostics) {
  const unsigned callers = positive_count(o, "--callers", 2),
                 rounds = positive_count(o, "--repetitions", 1);
  const unsigned outstanding = positive_count(o, "--outstanding", 4);
  const auto interval =
      unsigned_number(o.get("--arrival-us", "0"), "--arrival-us");
  if (callers < 2 || callers > 64 || outstanding > 64 || interval > 10000000 ||
      rounds > 100000)
    throw ToolError(
        "unsupported caller count, outstanding limit, interval, or rounds");
  const auto origin = Clock::now();
  std::mutex output;
  auto measure = [&](unsigned caller, unsigned repetition,
                     Clock::time_point arrival) {
    auto bound = inputs;
    auto before = Clock::now();
    auto submitted = take(context.submit(caller == 0 ? roi : full,
                                         std::move(bound), token, o.execution));
    const auto result = take(submitted.join());
    const auto end = Clock::now();
    std::lock_guard<std::mutex> guard(output);
    JsonWriter writer;
    auto* r = writer.object();
    writer.put(r, "caller", writer.integer(static_cast<std::uint64_t>(caller)));
    writer.put(r, "repetition",
               writer.integer(static_cast<std::uint64_t>(repetition)));
    writer.put(
        r, "submit_join_ns",
        writer.integer(static_cast<std::int64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - before)
                .count())));
    writer.put(r, "arrival_lag_ns",
               writer.integer(static_cast<std::int64_t>(
                   std::chrono::duration_cast<std::chrono::nanoseconds>(before -
                                                                        arrival)
                       .count())));
    writer.put(r, "tasks", writer.integer(result.diagnostics.completed_tasks));
    diagnostics->event("remark", "PS-CALLER", writer.finish(r));
  };
  std::vector<std::future<void>> pool;
  for (unsigned caller = 0; caller < callers; ++caller)
    pool.emplace_back(std::async(std::launch::async, [&, caller] {
      std::deque<std::future<void>> issued;
      for (unsigned rep = 0; rep < rounds; ++rep) {
        if (token.cancelled())
          break;
        if (interval == 0) {
          measure(caller, rep, Clock::now());
          continue;
        }
        const auto at = origin + std::chrono::microseconds(interval * rep);
        while (Clock::now() < at && !token.cancelled())
          std::this_thread::sleep_until(
              std::min(at, Clock::now() + std::chrono::milliseconds(2)));
        if (token.cancelled())
          break;
        if (issued.size() == outstanding) {
          issued.front().get();
          issued.pop_front();
        }
        issued.emplace_back(
            std::async(std::launch::async, measure, caller, rep, at));
      }
      for (auto& pending : issued)
        pending.get();
    }));
  for (auto& caller : pool)
    caller.get();
  interrupted();
}
}  // namespace ps::tools::psx
