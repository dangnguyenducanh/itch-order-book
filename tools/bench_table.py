#!/usr/bin/env python3
"""Markdown tables from the benchmark JSON files written by tools/bench_matrix.py.

    bench_table.py results/bench_full_day.json            headline table (SPEC section 7) + conditions table
    bench_table.py results/perf/p1_p2_prefetch.json       before/after table of one perf step

Every number is a median over the repetitions that ran, with the min-max spread in brackets.
"""
import json
import sys


def g(s, k, scale=1.0, fmt="{:.1f}"):
    if k not in s:
        return "-"
    v = s[k]
    return fmt.format(v["median"] * scale) + f" ({fmt.format(v['min'] * scale)}-{fmt.format(v['max'] * scale)})"


def med(s, k, scale=1.0, fmt="{:.1f}"):
    return fmt.format(s[k]["median"] * scale) if k in s else "-"


def main():
    d = json.load(open(sys.argv[1]))
    runs = d["runs"]
    names = []
    for key in runs:
        n, m = key.split("/")
        if n not in names:
            names.append(n)
    print(f"| Config | Throughput M msg/s (wall) | M msg/s (compute) | Mean ns/msg (wall) | p50 ns | p99 ns | p99.9 ns | Batch-64 p50 / p99 ns | Peak RSS MB | Allocations after first add |")
    print("|---|---|---|---|---|---|---|---|---|---|")
    for n in names:
        t = runs.get(n + "/throughput", {}).get("summary", {})
        l = runs.get(n + "/latency", {}).get("summary", {})
        b = runs.get(n + "/batch", {}).get("summary", {})
        rss_src = t or l or b
        thr = g(t, "msgs_per_s_wall", 1e-6, "{:.2f}") if t else "-"
        thc = g(t, "msgs_per_s_compute", 1e-6, "{:.2f}") if t else "-"
        mean = g(t, "ns_per_msg_wall", 1, "{:.1f}") if t else "-"
        p50 = g(l, "latency_all.p50_ns") if l else "-"
        p99 = g(l, "latency_all.p99_ns") if l else "-"
        p999 = g(l, "latency_all.p999_ns") if l else "-"
        bt = (med(b, "batch64.p50_ns") + " / " + med(b, "batch64.p99_ns")) if b else "-"
        rss = med(rss_src, "peak_rss_kb", 1 / 1024, "{:.0f}") if rss_src else "-"
        al = med(rss_src, "allocations.after_first_add", 1, "{:.0f}") if "allocations.after_first_add" in rss_src else "-"
        print(f"| {n} | {thr} | {thc} | {mean} | {p50} | {p99} | {p999} | {bt} | {rss} | {al} |")
    print()
    print("| Run | reps ok | 1-min load at start (min-max) | file resident % at start (min) | involuntary ctx switches (median) | timer overhead p50 ns |")
    print("|---|---|---|---|---|---|")
    for key, run in runs.items():
        s = run["summary"]
        if not s:
            print(f"| {key} | 0 | - | - | - | - |")
            continue
        load = f"{s['load1_start']['min']:.1f}-{s['load1_start']['max']:.1f}" if "load1_start" in s else "-"
        res = f"{s['file_resident_pct_start']['min']:.0f}" if "file_resident_pct_start" in s else "-"
        print(f"| {key} | {run['n_ok']} | {load} | {res} | {med(s, 'nivcsw', 1, '{:.0f}')} | {med(s, 'timer_overhead_p50_ns')} |")


if __name__ == "__main__":
    main()
