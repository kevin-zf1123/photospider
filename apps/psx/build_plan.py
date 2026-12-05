"""Compile, atomically publish, and launch one validated native Plan."""

import hashlib
import fcntl
import json
import os
import platform
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

PROJECT = """cmake_minimum_required(VERSION 3.21)
project(CompiledPlan LANGUAGES CXX)
find_package(Threads REQUIRED)
include("${PS_TARGETS}/kernel.cmake")
include("${PS_TARGETS}/runtime.cmake")
add_library(schedule OBJECT plan.cpp)
target_compile_features(schedule PRIVATE cxx_std_17)
target_include_directories(schedule PRIVATE "${PS_SOURCE}" "${PS_SOURCE}/apps" "${PS_SOURCE}/include")
add_executable(program $<TARGET_OBJECTS:schedule>)
target_link_libraries(program PRIVATE Photospider::photospider_psx)
"""


def digest(path):
    state = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            state.update(block)
    return state.hexdigest()


interrupted = False


def request_stop(_signum, _frame):
    global interrupted
    interrupted = True


def run_command(argv, *, capture=False, env=None):
    # The wrapper may receive SIGINT directly from psx, even when there is no tty.
    with tempfile.TemporaryFile() as diagnostics:
        process = subprocess.Popen(
            argv,
            env=env,
            start_new_session=True,
            stdout=diagnostics if capture else None,
            stderr=subprocess.STDOUT if capture else None,
        )
        sent = False
        while True:
            if interrupted and not sent:
                try:
                    os.killpg(process.pid, signal.SIGINT)
                except ProcessLookupError:
                    pass
                sent = True
            try:
                result = process.wait(timeout=0.05)
                break
            except subprocess.TimeoutExpired:
                continue
        if interrupted:
            raise KeyboardInterrupt()
        if capture and result:
            diagnostics.seek(max(0, diagnostics.tell() - 4000))
            raise RuntimeError(diagnostics.read().decode(errors="replace"))
        return result if result >= 0 else 128 - result


def main(config_path, source_path, output_path, timing, child_options):
    config, generated, dest = map(Path, (config_path, source_path, output_path))
    cmake, compiler, generator, src, build_type, toolchain, *libraries = (
        config.read_text().splitlines()
    )
    exports = config.parent
    initial_cache = exports / "initial-cache.cmake"
    cache = Path(
        os.environ.get(
            "PSX_COMPILED_CACHE", Path.home() / ".cache/photospider/compiled"
        )
    )
    cache = cache.resolve()
    cache.mkdir(parents=True, exist_ok=True, mode=0o700)
    if dest.resolve().is_relative_to(cache.resolve()):
        raise ValueError("compiled output must be outside the immutable cache")
    archives = json.loads(generated.with_name("archives.json").read_text())
    identity = hashlib.sha256()
    for archive in archives:
        identity.update(digest(Path(archive)).encode())
    for p in (
        generated,
        config,
        initial_cache,
        *([Path(toolchain)] if toolchain else []),
        Path(__file__),
        Path(compiler),
        exports / "kernel.cmake",
        exports / "runtime.cmake",
        Path(src) / "apps/psx/compiled.hpp",
        Path(src) / "plugins/executors/physical/compiled_plan.hpp",
        *map(Path, libraries),
    ):
        identity.update(digest(p).encode())
    identity.update(platform.machine().encode())
    build_env = os.environ.copy()
    for name in (
        "CXXFLAGS",
        "LDFLAGS",
        "SDKROOT",
        "MACOSX_DEPLOYMENT_TARGET",
        "CMAKE_OSX_ARCHITECTURES",
        "CMAKE_TOOLCHAIN_FILE",
    ):
        build_env.pop(name, None)
    identity.update(subprocess.check_output([compiler, "--version"]))
    key = identity.hexdigest()
    artifact = cache / key
    as_json = "--diagnostic-format=json" in child_options

    def event(message):
        if timing == "1":
            print(
                json.dumps(
                    dict(
                        version=1,
                        severity="remark",
                        id="PS-AOT",
                        stage="plan-compile",
                        message=message,
                    )
                )
                if as_json
                else message,
                file=sys.stderr,
                flush=True,
            )

    hit = artifact.exists()
    if not hit:
        with tempfile.TemporaryDirectory(prefix=".compile-", dir=cache) as temp:
            work = Path(temp)
            shutil.copyfile(generated, work / "plan.cpp")
            (work / "CMakeLists.txt").write_text(
                PROJECT
                + "".join(
                    f'target_link_libraries(program PRIVATE "${{PS_ARCHIVE_{i}}}")\n'
                    for i in range(len(archives))
                )
            )
            build = work / "build"
            run_command(
                [
                    cmake,
                    "-C",
                    initial_cache,
                    *(
                        [f"-DCMAKE_TOOLCHAIN_FILE:FILEPATH={toolchain}"]
                        if toolchain
                        else []
                    ),
                    "-S",
                    work,
                    "-B",
                    build,
                    "-G",
                    generator,
                    f"-DCMAKE_CXX_COMPILER={compiler}",
                    f"-DCMAKE_BUILD_TYPE={build_type}",
                    f"-DPS_TARGETS={exports}",
                    f"-DPS_SOURCE={src}",
                    *[
                        f"-DPS_ARCHIVE_{i}:FILEPATH={archive}"
                        for i, archive in enumerate(archives)
                    ],
                ],
                capture=True,
                env=build_env,
            )
            for stage, target in (("compile", "schedule"), ("link", "program")):
                start = time.monotonic_ns()
                run_command(
                    [
                        cmake,
                        "--build",
                        build,
                        "--target",
                        target,
                        *(["--config", build_type] if build_type else []),
                    ],
                    capture=True,
                    env=build_env,
                )
                event(f"{stage} wall_ns={time.monotonic_ns() - start}")
            binary = build / "program"
            if not binary.exists():
                binary = build / build_type / "program"
            try:
                os.link(binary, artifact)
            except FileExistsError:
                pass
    # Serialize updates to each requested path, independently of the immutable cache key.
    if interrupted:
        raise KeyboardInterrupt()
    dest_key = hashlib.sha256(os.fsencode(dest.resolve())).hexdigest()
    with (cache / (".publish-" + dest_key + ".lock")).open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        publish_artifact(cache, artifact, dest)
    event(
        f"cache_hit={int(hit)} artifact_bytes={artifact.stat().st_size} identity={key}"
    )
    start = time.monotonic_ns()
    if interrupted:
        raise KeyboardInterrupt()
    status = run_command([artifact, *child_options])
    event(f"child start_to_exit_ns={time.monotonic_ns() - start}")
    return status


def publish_artifact(cache, artifact, dest):
    # Only published executables from this cache are replaceable destinations.
    if dest.is_symlink():
        raise ValueError(f"compiled output is a symlink: {dest}")
    existed = dest.exists()
    previous = digest(dest) if existed and dest.is_file() else None
    if previous is not None and previous == digest(artifact):
        return
    if existed and not any(
        p.is_file()
        and (
            os.path.samefile(p, dest)
            or (p.stat().st_size == dest.stat().st_size and digest(p) == previous)
        )
        for p in cache.glob("[0-9a-f]" * 64)
    ):
        raise ValueError(f"compiled output already exists: {dest}")
    if not dest.exists() or not os.path.samefile(dest, artifact):
        with tempfile.TemporaryDirectory(
            dir=dest.parent, prefix=".psx-publish-"
        ) as temp:
            staged = Path(temp) / "program"
            shutil.copy2(artifact, staged)
            if existed:
                os.replace(staged, dest)
            else:
                os.link(staged, dest)


if __name__ == "__main__":
    signal.signal(signal.SIGINT, request_stop)
    signal.signal(signal.SIGTERM, request_stop)
    try:
        sys.exit(main(*sys.argv[1:5], sys.argv[5:]))
    except KeyboardInterrupt:
        sys.exit(130)
    except (ValueError, OSError, RuntimeError) as exc:
        message = str(exc)
        print(
            json.dumps(
                dict(
                    version=1,
                    severity="error",
                    stage="plan-compile",
                    id="PS-AOT",
                    message=message,
                )
            )
            if "--diagnostic-format=json" in sys.argv[5:]
            else f"psx plan-compile: {message}",
            file=sys.stderr,
        )
        sys.exit(1)
