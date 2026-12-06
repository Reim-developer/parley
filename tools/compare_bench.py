#!/usr/bin/env python3
"""Compare two parley benchmark result files.

Reads two JSON files produced by tools/run_bench.py, takes
the per-case median CPU time from each, and reports the
percentage delta per case. A case slower than the noise
threshold (default 5%), or an allocs/op increase above
0.05, is a regression; the process exits nonzero when any
regression is present. Cases missing on either side are
reported but do not affect the exit code.

Usage:
    python3 tools/compare_bench.py OLD.json NEW.json
        [--threshold PERCENT]
"""

import argparse
import json
import sys


def medians(path):
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    out = {}
    for entry in data.get("benchmarks", []):
        if entry.get("aggregate_name") == "median":
            out[entry["run_name"]] = entry
    if not out:
        for entry in data.get("benchmarks", []):
            if "aggregate_name" not in entry:
                out[entry["run_name"]] = entry
    return out, data.get("parley_environment", {})


def fmt_env(env):
    if not env:
        return "unknown"
    commit = str(env.get("git_commit", "unknown"))[:7]
    return f"{env.get('date', '?')} commit {commit}"


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("old")
    ap.add_argument("new")
    ap.add_argument("--threshold", type=float, default=5.0,
                    help="regression threshold in percent (default 5)")
    args = ap.parse_args()

    old, old_env = medians(args.old)
    new, new_env = medians(args.new)
    print(f"old: {args.old} ({fmt_env(old_env)})")
    print(f"new: {args.new} ({fmt_env(new_env)})")
    print(f"threshold: {args.threshold:.1f}%")
    print()
    print(f"{'benchmark':<44} {'old ns':>12} {'new ns':>12} "
          f"{'delta %':>9}  verdict")

    regressions = 0
    rows = []
    for name in sorted(set(old) | set(new)):
        if name not in old:
            rows.append((name, None, new[name].get("cpu_time"), None,
                         "only in new"))
            continue
        if name not in new:
            rows.append((name, old[name].get("cpu_time"), None, None,
                         "only in old"))
            continue
        o = old[name].get("cpu_time")
        n = new[name].get("cpu_time")
        if not o or not n:
            rows.append((name, o, n, None, "no timing"))
            continue
        delta = (n - o) / o * 100.0
        verdict = ""
        if delta > args.threshold:
            verdict = "REGRESSION"
            regressions += 1
        elif delta < -args.threshold:
            verdict = "improved"
        oa = old[name].get("allocs/op")
        na = new[name].get("allocs/op")
        if isinstance(oa, (int, float)) and isinstance(na, (int, float)) \
                and na - oa > 0.05:
            verdict = (verdict + " " if verdict else "") + \
                f"ALLOC +{na - oa:.2f}/op"
            regressions += 1
        rows.append((name, o, n, delta, verdict))

    for name, o, n, delta, verdict in rows:
        o_s = f"{o:.1f}" if isinstance(o, (int, float)) else "-"
        n_s = f"{n:.1f}" if isinstance(n, (int, float)) else "-"
        d_s = f"{delta:+.1f}" if isinstance(delta, (int, float)) else "-"
        print(f"{name:<44} {o_s:>12} {n_s:>12} {d_s:>9}  {verdict}")

    print()
    if regressions:
        print(f"result: {regressions} regression(s) beyond threshold")
        return 1
    print("result: no regressions beyond threshold")
    return 0


if __name__ == "__main__":
    sys.exit(main())
