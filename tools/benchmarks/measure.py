#!/usr/bin/env python3
"""Measure release builds with a local KIRX executable and a warmed dependency cache."""

import argparse
import json
import os
from pathlib import Path
import platform
import shlex
import shutil
import statistics
import subprocess
import tempfile
import time


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
EXE = ".exe" if os.name == "nt" else ""


def invoke(command, directory, env):
    start = time.perf_counter_ns()
    result = subprocess.run(command, cwd=directory, env=env, capture_output=True, text=True)
    elapsed = (time.perf_counter_ns() - start) / 1_000_000
    if result.returncode:
        raise SystemExit(f"{shlex.join(map(str, command))}\n{result.stdout}{result.stderr}")
    phases = {"wall": elapsed}
    for line in result.stderr.splitlines():
        if line.startswith("kirx-timing "):
            _, name, microseconds = line.split()
            phases[name] = int(microseconds) / 1000
    return phases, result.stdout


def record(samples, name, command, directory, env, *, expect=None):
    phases, stdout = invoke(command, directory, env)
    lines = stdout.splitlines()
    if name == "run/multi":
        if len(lines) != 4:
            raise SystemExit(f"Unexpected output for {name}: {stdout!r}")
        measured = lines.pop().split()
        for phase, value in zip(("collections", "strings", "arithmetic"), measured, strict=True):
            phases[phase] = float(value)
    if expect is not None and lines != expect:
        raise SystemExit(f"Unexpected output for {name}: {stdout!r}")
    if name.startswith("build/") and "native-build" not in phases:
        raise SystemExit("Rebuild KIRX with KIRX_BUILD_TIMING instrumentation first.")
    samples.setdefault(name, []).append(phases)


def measure_single(directory, kirx, env, repeats, samples):
    source = (HERE / "single.kirx").read_text()
    binary = directory / ("single" + EXE)
    for iteration in range(repeats):
        variants = [("explicit", source), ("auto", source.replace("int square", "auto square"))]
        if iteration % 2:
            variants.reverse()
        for variant, code in variants:
            path = directory / (variant + ".kirx")
            path.write_text(code)
            record(samples, f"build/single/{variant}",
                   [kirx, "build", "--release", path, "-o", binary], directory, env)


def measure_project(kind, directory, kirx, env, repeats, samples):
    build = [kirx, "build", "--release"]
    if kind == "multi":
        shutil.copytree(HERE / "multi", directory)
        edited = directory / "src/work.kirx"
        marker = "state * 48271"
        change = "state * 48272"
        executable = "bench_multi"
        expect = ["1999999000000", "17888890", "537581391"]
    else:
        shutil.copytree(ROOT / "examples/gfx/triangle_raw", directory,
                        ignore=shutil.ignore_patterns("target", "triangle.ppm", "kirx.lock"))
        edited = directory / "src/main.kirx"
        marker = "rgba[top] > 200"
        change = "rgba[top] > 201"
        executable = "triangle_raw"
        expect = ["Vulkan triangle verified"]
        # Populate the isolated copy's lockfile and vcpkg installed tree first.
        record(samples, "prepare/vulkan/first-build", build, directory, env)

    source = edited.read_text()
    if source.count(marker) != 1:
        raise SystemExit(f"Could not find unique edit marker in {edited}")
    binary = directory / "target/release" / (executable + EXE)
    target = directory / "target"
    for _ in range(repeats):
        edited.write_text(source)
        if target.exists():
            for entry in target.iterdir():
                if entry.name != "vcpkg_installed":
                    if entry.is_dir():
                        shutil.rmtree(entry)
                    else:
                        entry.unlink()
        record(samples, f"build/{kind}/clean", build, directory, env)
        record(samples, f"build/{kind}/unchanged", build, directory, env)
        record(samples, f"run/{kind}", [binary], directory, env, expect=expect)
        edited.write_text(source.replace(marker, change))
        record(samples, f"build/{kind}/edit", build, directory, env)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kirx", type=lambda value: Path(value).resolve())
    parser.add_argument("--repeats", type=int, default=5)
    parser.add_argument("--skip-vulkan", action="store_true")
    args = parser.parse_args()
    if args.repeats < 1:
        parser.error("--repeats must be positive")

    env = os.environ.copy()
    env.update(KIRX_BUILD_TIMING="1", KIRX_LANG="en")
    env["CXX"] = env.get("CXX") or shutil.which("clang++") or shutil.which("g++") or "c++"
    samples = {}
    with tempfile.TemporaryDirectory(prefix="kirx-bench-") as temp:
        work = Path(temp)
        measure_single(work, args.kirx, env, args.repeats, samples)
        measure_project("multi", work / "multi", args.kirx, env, args.repeats, samples)
        if not args.skip_vulkan:
            measure_project("vulkan", work / "vulkan", args.kirx, env, args.repeats, samples)
    print(json.dumps({
        "machine": platform.platform(),
        "cpu_count": os.cpu_count(),
        "cpu": platform.processor(),
        "kirx": invoke([args.kirx, "--version"], ROOT, env)[1].strip(),
        "compiler": invoke([*shlex.split(env["CXX"]), "--version"], ROOT, env)[1].splitlines()[0],
        "cmake": invoke(["cmake", "--version"], ROOT, env)[1].splitlines()[0],
        "ninja": invoke(["ninja", "--version"], ROOT, env)[1].strip(),
        "configuration": "release",
        "precompile_runtime_requested": env.get("KIRX_PCH") == "1",
        "repeats": args.repeats,
        "unit": "ms",
        "median": {
            name: {phase: round(statistics.median(run.get(phase, 0) for run in runs), 3)
                   for phase in sorted(set().union(*runs))}
            for name, runs in samples.items()
        },
    }, indent=2))


if __name__ == "__main__":
    main()
