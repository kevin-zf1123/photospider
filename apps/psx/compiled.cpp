#include "psx/compiled.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <fstream>
#include <functional>
#include <iomanip>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "psx/callers.hpp"
#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif
#include "common/file_io.hpp"
#include "common/json.hpp"
#include "common/process.hpp"
#include "photospider/compiler/artifact.hpp"
#include "photospider/core/content_digest.hpp"

namespace ps::tools::psx {
namespace {
#if !defined(_WIN32)
std::string literal(const std::string& value) {
  // All generated strings are data, including newlines, quotes and non-ASCII
  // paths.
  std::ostringstream out;
  out << '"';
  for (unsigned char ch : value) {
    if (ch >= 32 && ch < 127 && ch != '"' && ch != '\\' && ch != '?')
      out << ch;
    else
      out << '\\' << std::oct << std::setw(3) << std::setfill('0')
          << static_cast<unsigned>(ch);
  }
  out << '"';
  return out.str();
}
using Id = physical::Id;
using Row = std::vector<Id>;
// Emit one affine expression per physical index for a maximal contiguous range
// with constant arity and strides. ID arithmetic uses signed 64-bit
// differences.
template <class Extract, class Emit>
void segments(std::ostream& out, const physical::Program& p, Extract extract,
              Emit emit) {
  struct Segment {
    std::size_t first;
    Row base;
    std::vector<std::int64_t> step;
  };
  std::vector<Segment> ranges;
  for (std::size_t first = 0; first < p.tasks.size();) {
    Row base = extract(p.tasks[first]);
    std::vector<std::int64_t> step(base.size());
    auto end = first + 1;
    if (end < p.tasks.size()) {
      Row next = extract(p.tasks[end]);
      if (next.size() == base.size()) {
        for (std::size_t j = 0; j < base.size(); ++j)
          step[j] = static_cast<std::int64_t>(next[j]) - base[j];
        ++end;
        auto previous = std::move(next);
        while (end < p.tasks.size()) {
          auto current = extract(p.tasks[end]);
          if (current.size() != base.size())
            break;
          bool matches = true;
          for (std::size_t j = 0; j < base.size(); ++j)
            matches &=
                static_cast<std::int64_t>(current[j]) - previous[j] == step[j];
          if (!matches)
            break;
          previous = std::move(current);
          ++end;
        }
      }
    }
    ranges.push_back({first, std::move(base), std::move(step)});
    first = end;
  }
  std::function<void(std::size_t, std::size_t)> dispatch =
      [&](std::size_t begin, std::size_t end) {
        if (begin == end)
          return;
        if (end - begin > 1) {
          const auto mid = begin + (end - begin) / 2;
          out << "if(t<" << ranges[mid].first << "u){\n";
          dispatch(begin, mid);
          out << "}else{\n";
          dispatch(mid, end);
          out << "}\n";
          return;
        }
        const auto& range = ranges[begin];
        auto index = [&](std::size_t j) {
          auto expr = std::to_string(range.base[j]);
          if (range.step[j])
            expr += "+(" + std::to_string(range.step[j]) + "LL)*(t-" +
                    std::to_string(range.first) + "u)";
          return expr;
        };
        emit(range.base, range.step, index);
      };
  dispatch(0, ranges.size());
}
// Consecutive read/write slots with the same affine geometry become a loop.
// A different task slope or within-row index delta starts a new segment.
template <class Index, class Emit>
void slots(std::ostream& out, const Row& row,
           const std::vector<std::int64_t>& task_step, std::size_t width,
           Index index, Emit emit) {
  const auto count = row.size() / width;
  for (std::size_t first = 0; first < count;) {
    std::size_t end = first + 1;
    while (end < count) {
      bool regular = true;
      for (std::size_t k = 0; k < width; ++k) {
        auto at = end * width + k;
        auto initial = first * width + k;
        if (task_step[at] != task_step[initial] ||
            (end > first + 1 &&
             static_cast<std::int64_t>(row[at]) - row[at - width] !=
                 static_cast<std::int64_t>(row[initial + width]) -
                     row[initial]))
          regular = false;
      }
      if (!regular)
        break;
      ++end;
    }
    bool loop = end - first > 2;
    if (loop)
      out << "for(Id j=0;j<" << end - first << "u;++j){\n";
    for (auto i = first; i < (loop ? first + 1 : end); ++i) {
      auto value = [&](std::size_t k) {
        auto expr = index(i * width + k);
        if (loop) {
          auto delta = static_cast<std::int64_t>(row[(i + 1) * width + k]) -
                       row[i * width + k];
          if (delta)
            expr += "+(" + std::to_string(delta) + "LL)*j";
        }
        return expr;
      };
      emit(value, std::to_string(i) + (loop ? "+j" : ""));
    }
    if (loop)
      out << "}\n";
    first = end;
  }
}
void emit_dispatch(std::ostream& out, const ExecutionPlan& plan) {
  const auto& p = plan.program();
  out << "using "
         "Code=ps::execution_internal::CompiledPlanCode;\n"
         "using Id=Code::Id;\nstatic void successors(Id t,void* c,Code::Visit "
         "v){\n";
  segments(
      out, p, [](const auto& task) { return task.successors; },
      [&](const Row& row, const auto& step, const auto& index) {
        slots(out, row, step, 1, index, [&](const auto& v, const auto&) {
          out << "v(c," << v(0) << ");\n";
        });
      });
  out << "}\nstatic void reads(Id t,void* c,Code::Read r){\n";
  segments(
      out, p,
      [](const auto& task) {
        Row row;
        for (const auto& read : task.reads)
          row.insert(row.end(), {read.tile, read.layout, read.port});
        return row;
      },
      [&](const Row& row, const auto& step, const auto& index) {
        slots(out, row, step, 3, index, [&](const auto& v, const auto&) {
          out << "r(c," << v(0) << "," << v(1) << "," << v(2) << ");\n";
        });
      });
  out << "}\nstatic void writes(Id t,void* c,Code::Write w){\n";
  segments(
      out, p, [](const auto& task) { return task.writes; },
      [&](const Row& row, const auto& step, const auto& index) {
        slots(out, row, step, 1, index,
              [&](const auto& v, const auto& ordinal) {
                out << "w(c," << v(0) << "," << ordinal << ");\n";
              });
      });
  out << "}\nstatic void bindings(Id t,void* c,Code::Read r,Code::Write "
         "w){reads(t,c,r);writes(t,c,w);}\n"
         "static Id transition(Id b,void* "
         "c,bool(*cond)(void*,Id)){switch(b){\n";
  for (std::size_t i = 0; i < p.blocks.size(); ++i) {
    const auto& b = p.blocks[i];
    out << "case " << i << ":return ";
    if (b.end == physical::EndKind::Branch)
      out << "cond(c," << p.values[b.condition].tiles[0] << ")?0:1";
    else
      out << (b.end == physical::EndKind::Jump ? "0" : "UINT32_MAX");
    out << ";\n";
  }
  out << "default:return UINT32_MAX;}}\nstatic const Code "
         "code{"
      << literal(execution_internal::compiled_runtime_identity())
      << ",successors,bindings,transition};\n";
}
void generate(std::ostream& out, const ExecutionPlan& plan,
              const Invocation& options, const fs::path& build_dir) {
  out << "#include \"psx/compiled.hpp\"\nnamespace full {\n";
  emit_dispatch(out, plan);
  out << "}\n";
  const bool competition = positive_count(options, "--callers", 1) > 1;
  if (competition) {
    out << "namespace roi {\n";
    emit_dispatch(out, foreground_plan(plan));
    out << "}\n";
  }
  std::vector<std::string> dynamic_modules, symbols;
  JsonWriter manifest;
  auto* archives = manifest.array();
  for (const auto& name : options.libraries) {
    const auto sidecar = fs::path(name + ".aot.json");
    if (!fs::exists(sidecar)) {
      dynamic_modules.push_back(name);
      continue;
    }
    Files files;
    JsonDocument doc(files.read(sidecar, 65536));
    auto root = doc.root();
    root.fields({"archive", "symbol"});
    const auto symbol = root.at("symbol").text();
    if (symbol.size() > 256 ||
        !std::regex_match(symbol, std::regex("[A-Za-z_][A-Za-z0-9_]*")))
      throw ToolError("invalid static operation module symbol");
    const auto archive =
        fs::absolute(sidecar.parent_path() / root.at("archive").text());
    if (!fs::is_regular_file(archive))
      throw ToolError("missing static operation archive: " + archive.string());
    manifest.push(archives, manifest.str(archive.string()));
    symbols.push_back(symbol);
    out << "extern \"C\" const ps_operation_module_v10* " << symbol << "();\n";
  }
  Files{}.write(build_dir / "archives.json", manifest.finish(archives));
  out << "static const ps::tools::psx::StaticModule linked[]={";
  for (const auto& symbol : symbols)
    out << symbol << ",";
  out << "nullptr};\nstatic const char* paths[]={";
  for (const auto& name : dynamic_modules)
    out << literal(fs::absolute(name).string()) << ",";
  out << "nullptr};\nstatic const char* hashes[]={";
  for (const auto& name : dynamic_modules)
    out << literal(file_digest(name)) << ",";
  out << "nullptr};\nint main(int n,char** v){static const "
         "ps::tools::psx::EmbeddedPlan plan{\n"
      << literal(take(CompilerArtifact::export_plan(plan)))
      << ",&full::code,paths,hashes," << dynamic_modules.size() << ",linked,"
      << (competition ? "&roi::code" : "nullptr")
      << "};return ps::tools::psx::compiled_main(n,v,plan);}\n";
}
#endif
}  // namespace
std::string file_digest(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input)
    throw ToolError("cannot read module " + path, 4);
  content_internal::Sha256 hash;
  std::array<char, 65536> buffer;
  while (input) {
    input.read(buffer.data(), buffer.size());
    hash.bytes(buffer.data(), static_cast<std::size_t>(input.gcount()));
  }
  if (!input.eof())
    throw ToolError("module read failed " + path, 4);
  return hash.finish();
}
int compile_and_run(const ExecutionPlan& plan, const Invocation& options,
                    const std::string& destination,
                    const std::string* child_stdin) {
#if defined(_WIN32)
  (void)plan;
  (void)options;
  (void)destination;
  (void)child_stdin;
  throw ToolError("compiled Plan toolchain requires POSIX process support");
#else
  std::string pattern =
      (fs::temp_directory_path() / "psx-plan-XXXXXX").string();
  if (!mkdtemp(pattern.data()))
    throw ToolError("cannot create compilation directory", 4);
  struct Cleanup {
    fs::path dir;
    ~Cleanup() {
      std::error_code ec;
      fs::remove_all(dir, ec);
    }
  } cleanup{pattern};
  const auto source = cleanup.dir / "plan.cpp";
  std::ofstream output(source);
  generate(output, plan, options, cleanup.dir);
  output.close();
  if (!output)
    throw ToolError("cannot write generated Plan source", 4);
  std::vector<std::string> args{
      PSX_AOT_PYTHON, PSX_AOT_BUILDER,
      PSX_AOT_CONFIG, source.string(),
      destination,    options.has("--time-report") ? "1" : "0"};
  for (const auto& item : options.values) {
    if (item.first == "--compiled-output" || item.first == "--executor" ||
        item.first == "--outputs" || item.first == "--requests" ||
        item.first == "-o")
      continue;
    args.push_back(item.first + "=" + item.second);
  }
  if (!options.has("--check"))
    args.push_back("-o" + output_path(options));
  for (const auto& flag : options.flags)
    args.push_back(flag);
  std::vector<char*> argv;
  for (auto& arg : args)
    argv.push_back(arg.data());
  argv.push_back(nullptr);
  posix_spawn_file_actions_t actions;
  if (posix_spawn_file_actions_init(&actions) != 0)
    throw ToolError("cannot initialize child file actions", 4);
  struct Actions {
    posix_spawn_file_actions_t* p;
    ~Actions() { posix_spawn_file_actions_destroy(p); }
  } action_guard{&actions};
  if (child_stdin) {
    auto path = cleanup.dir / "stdin";
    std::ofstream manifest(path, std::ios::binary);
    manifest.write(child_stdin->data(), child_stdin->size());
    manifest.close();
    if (!manifest ||
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, path.c_str(),
                                         O_RDONLY, 0) != 0)
      throw ToolError("cannot forward input manifest", 4);
  }
  pid_t child;
  if (posix_spawn(&child, argv[0], &actions, nullptr, argv.data(), environ))
    throw ToolError("cannot start Plan compiler", 4);
  int status = 0;
  bool sent = false;
  for (;;) {
    auto waited = waitpid(child, &status, WNOHANG);
    if (waited == child)
      break;
    if (waited < 0 && errno != EINTR)
      throw ToolError("cannot wait for Plan compiler", 4);
    if (!sent && interruption_requested()) {
      kill(child, SIGINT);
      sent = true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
#endif
}
}  // namespace ps::tools::psx
