#!/usr/bin/env python3
"""Build and run the parley benchmarks; record results as JSON.

Builds the Release benchmark target, runs it under Google
Benchmark with repetitions and aggregate-only JSON output,
merges environment metadata (git commit, compiler, CPU,
kernel, date) under a "parley_environment" key, and writes
bench/results/<YYYY-MM-DD>-<shortcommit>.json. A median
summary table is printed on stdout.

Result files are regenerable artifacts and are gitignored;
docs/performance.md records the published numbers together
with the commit they were measured at.

Usage:
    python3 tools/run_bench.py [--build-dir DIR]
        [--repetitions N] [--min-time SECONDS]
        [--filter REGEX] [--skip-build]
"""

import argparse
import datetime
import json
import os
import platform
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def run(cmd, **kw):
    print("+", " ".join(cmd), file=sys.stderr)
    return subprocess.run(cmd, check=True, **kw)


def capture(cmd):
    try:
        out = subprocess.run(cmd, check=True, capture_output=True,
                             text=True, cwd=REPO)
        return out.stdout.strip()
    except (subprocess.CalledProcessError, OSError):
        return "unknown"


def cpu_model():
    try:
        with open("/proc/cpuinfo", encoding="utf-8", errors="replace") as f:
            for line in f:
                if line.startswith("model name"):
                    return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return platform.processor() or "unknown"


def compiler_info(build_dir):
    cache = os.path.join(build_dir, "CMakeCache.txt")
    compiler = "unknown"
    try:
        with open(cache, encoding="utf-8", errors="replace") as f:
            for line in f:
                if line.startswith("CMAKE_CXX_COMPILER:"):
                    compiler = line.split("=", 1)[1].strip()
                    break
    except OSError:
        pass
    version = "unknown"
    if compiler != "unknown":
        version = capture([compiler, "--version"]).splitlines()[0] \
            if capture([compiler, "--version"]) else "unknown"
    return compiler, version


def environment(build_dir, args):
    commit = capture(["git", "rev-parse", "HEAD"])
    dirty = capture(["git", "status", "--porcelain"]) != ""
    compiler, version = compiler_info(build_dir)
    return {
        "date": datetime.date.today().isoformat(),
        "git_commit": commit,
        "git_dirty": dirty,
        "compiler": compiler,
        "compiler_version": version,
        "build_type": "Release",
        "cpu": cpu_model(),
        "kernel": platform.release(),
        "os": platform.system(),
        "repetitions": args.repetitions,
        "min_time_seconds": args.min_time,
    }


def medians(data):
    out = {}
    for entry in data.get("benchmarks", []):
        if entry.get("aggregate_name") == "median":
            out[entry["run_name"]] = entry
    if not out:
        for entry in data.get("benchmarks", []):
            if "aggregate_name" not in entry:
                out[entry["run_name"]] = entry
    return out


def print_summary(data):
    med = medians(data)
    print(f"{'benchmark':<44} {'median ns':>12} {'allocs/op':>10}")
    for name in sorted(med):
        e = med[name]
        cpu = e.get("cpu_time", float("nan"))
        allocs = e.get("allocs/op")
        allocs_s = f"{allocs:.3f}" if isinstance(allocs, (int, float)) \
            else "-"
        print(f"{name:<44} {cpu:>12.1f} {allocs_s:>10}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--build-dir", default=os.path.join(REPO, "build-bench"))
    ap.add_argument("--repetitions", type=int, default=7)
    ap.add_argument("--min-time", type=float, default=0.5,
                    help="minimum seconds per benchmark repetition")
    ap.add_argument("--filter", default=None,
                    help="Google Benchmark filter regex")
    ap.add_argument("--skip-build", action="store_true")
    args = ap.parse_args()

    build_dir = os.path.abspath(args.build_dir)
    exe = os.path.join(build_dir, "parley_bench")
    if not args.skip_build:
        run(["cmake", "-S", REPO, "-B", build_dir,
             "-DCMAKE_BUILD_TYPE=Release",
             "-DPARLEY_BUILD_TESTS=OFF",
             "-DPARLEY_BUILD_EXAMPLES=OFF",
             "-DPARLEY_BUILD_BENCH=ON"], cwd=REPO)
        run(["cmake", "--build", build_dir, "--target", "parley_bench",
             "-j", "2"], cwd=REPO)
    if not os.path.exists(exe):
        print(f"benchmark binary not found: {exe}", file=sys.stderr)
        return 1

    results_dir = os.path.join(REPO, "bench", "results")
    os.makedirs(results_dir, exist_ok=True)
    env = environment(build_dir, args)
    short = env["git_commit"][:7] if env["git_commit"] != "unknown" \
        else "unknown"
    out_path = os.path.join(results_dir, f"{env['date']}-{short}.json")
    raw_path = out_path + ".raw"

    cmd = [exe,
           "--benchmark_format=json",
           f"--benchmark_out={raw_path}",
           f"--benchmark_repetitions={args.repetitions}",
           "--benchmark_report_aggregates_only=true",
           f"--benchmark_min_time={args.min_time}s"]
    if args.filter:
        cmd.append(f"--benchmark_filter={args.filter}")
    run(cmd, cwd=REPO)

    with open(raw_path, encoding="utf-8") as f:
        data = json.load(f)
    os.remove(raw_path)
    data["parley_environment"] = env
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=2)
        f.write("\n")

    print(f"results: {out_path}")
    print_summary(data)
    return 0


if __name__ == "__main__":
    sys.exit(main())
