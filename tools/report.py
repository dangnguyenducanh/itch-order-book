#!/usr/bin/env python3
"""Prints the README tables and the CV bullet from results/*.json. No number is typed here except the published ones.

    python tools/report.py                  all sections
    python tools/report.py bullet           only the CV bullet (exits 1 if a slot cannot be filled)

Sections: results (headline table), conditions, per-type (V4 latency per message type), counts (M1 vs published),
validation (M2/M3 checks), micro (Google Benchmark), cooper (M5), bullet.
"""
import json
import os
import sys

R = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "results")

# What each benchmark variant is (the "What it does" column of the README).
WHAT = {
    "V0_walk": "read the 2-byte length of each frame and skip (memory floor)",
    "V1_parse": "decode every field of every message into checksums, no book",
    "V2_ref_book": "`std::map` + `unordered_map` reference book",
    "V3_first_version": "fast book, first correct version (no prefetch)",
    "V4_fast": "**fast book, final** (look-ahead prefetch of order slot and level tails)",
    "V5_binary_search": "V4 with binary search over all price levels",
    "V6_flat_array": "V4 with a flat array indexed by ref (3.9 GB)",
}

# Published values for the full-day counts (SPEC section 5 M1: lobster README "Pass 1 result").
PUBLISHED_COUNTS = {"total": 368366634, "A": 162970455, "F": 1725898, "D": 158273361, "U": 27222746,
                    "E": 8096995, "C": 158886, "X": 4669874, "P": 1326184}
PUBLISHED_OTHER_SUM = 3922235


def load(name):
    with open(os.path.join(R, name)) as f:
        return json.load(f)


def v(s, k, scale=1.0, fmt="{:.1f}"):
    return fmt.format(s[k]["median"] * scale) if k in s else "-"


def spread(s, k, scale=1.0, fmt="{:.2f}"):
    x = s[k]
    return f"{fmt.format(x['min'] * scale)}-{fmt.format(x['max'] * scale)}"


def runs_by_name(bench):
    out = {}
    for key, run in bench["runs"].items():
        n, mode = key.split("/")
        out.setdefault(n, {})[mode] = run["summary"]
    return out


def results_table(bench):
    print("| Variant | What it does | Throughput M msg/s (min-max) | Mean ns/msg | p50 ns | p99 ns | p99.9 ns | Batch-64 p50 / p99 ns | Peak RSS MB | Allocations after first add |")
    print("|---|---|---|---|---|---|---|---|---|---|")
    for n, m in runs_by_name(bench).items():
        t, l, b = m.get("throughput", {}), m.get("latency", {}), m.get("batch", {})
        thr = f"{v(t, 'msgs_per_s_wall', 1e-6, '{:.2f}')} ({spread(t, 'msgs_per_s_wall', 1e-6)})"
        rss = v(t or l, "peak_rss_kb", 1 / 1024, "{:.0f}")
        al = v(t, "allocations.after_first_add", 1, "{:.0f}") if "allocations.after_first_add" in t else "-"
        bt = f"{v(b, 'batch64.p50_ns')} / {v(b, 'batch64.p99_ns')}" if b else "-"
        print(f"| {n.split('_', 1)[0]} {n.split('_', 1)[1].replace('_', ' ')} | {WHAT[n]} | {thr} | {v(t, 'ns_per_msg_wall')} | "
              f"{v(l, 'latency_all.p50_ns')} | {v(l, 'latency_all.p99_ns')} | {v(l, 'latency_all.p999_ns')} | {bt} | {rss} | {al} |")


def conditions_table(bench):
    print("| Run | reps ok | 1-min load at start (min-max) | file resident % at start (min) | involuntary ctx switches (median) |")
    print("|---|---|---|---|---|")
    for key, run in bench["runs"].items():
        s = run["summary"]
        load = f"{s['load1_start']['min']:.1f}-{s['load1_start']['max']:.1f}"
        print(f"| {key} | {run['n_ok']} | {load} | {s['file_resident_pct_start']['min']:.0f} | {v(s, 'nivcsw', 1, '{:.0f}')} |")
    s = bench["runs"]["V4_fast/latency"]["summary"]
    reps = bench["runs"]["V4_fast/latency"]["reps"]
    print(f"\ncore {bench['core']}, started {bench['started']}, finished {bench['finished']}, TSC {reps[0]['tsc_hz'] / 1e9:.3f} GHz, "
          f"timer overhead (rdtsc+lfence pair, p50) {v(s, 'timer_overhead_p50_ns', 1, '{:.2f}')} ns, included in every latency figure.")


def per_type_table(bench):
    s = bench["runs"]["V4_fast/latency"]["summary"]
    print("| Type | Messages | p50 ns | p99 ns | p99.9 ns |")
    print("|---|---|---|---|---|")
    for t in ["A", "F", "E", "C", "X", "D", "U", "other", "all"]:
        n = int(s[f"latency_{t}.count"]["median"])
        print(f"| {t} | {n:,} | {v(s, f'latency_{t}.p50_ns')} | {v(s, f'latency_{t}.p99_ns')} | {v(s, f'latency_{t}.p999_ns')} |")


def counts_table():
    c = load("counts_full_day.json")
    print("| Quantity | Measured (`itch_count`) | Published | Equal |")
    print("|---|---|---|---|")
    for k, want in PUBLISHED_COUNTS.items():
        got = c["total"] if k == "total" else c["types"][k]["count"]
        print(f"| {'all messages' if k == 'total' else 'type ' + k} | {got:,} | {want:,} | {'yes' if got == want else 'NO'} |")
    other = c["total"] - sum(c["types"][k]["count"] for k in PUBLISHED_COUNTS if k != "total")
    print(f"| the other 14 types together | {other:,} | {PUBLISHED_OTHER_SUM:,} | {'yes' if other == PUBLISHED_OTHER_SUM else 'NO'} |")
    print(f"\nframe-length mismatches {c['frame_length_mismatches']}, unknown types {c['unknown_types']}, "
          f"max order ref {c['max_ref']:,}, max stock locate {c['max_locate']:,}, {c['types']['R']['count']:,} stock directory messages, "
          f"last message `{c['last_type']}` with event `{c['last_system_event']}`.")


def validation_table():
    rows = load("validation_book.json")
    print("| Check | Expected | Measured | Result |")
    print("|---|---|---|---|")
    for r in rows:
        if r["kind"] == "published" or "fast book == independent" in r["name"] or "Python" in r["name"]:
            e, m = r["expected"], r["measured"]
            print(f"| {r['name']} | {e} | {m} | {'ok' if r['ok'] else 'DIFFERS'} |")
    n_ok = sum(1 for r in rows if r["ok"])
    print(f"\n{n_ok} of {len(rows)} checks in `results/validation_book.json` are ok; the rest are the rows marked DIFFERS above.")


def micro_table():
    d = load("micro.json")
    print("| Benchmark | median of 5 (ns) |")
    print("|---|---|")
    for b in d["benchmarks"]:
        if b.get("aggregate_name") == "median":
            print(f"| `{b['run_name']}` | {b['real_time']:.2f} |")


def cooper_section():
    p = os.path.join(R, "cooper_vs_ours.json")
    if not os.path.exists(p):
        print("`results/cooper_vs_ours.json` does not exist: V7 was not run (see README, section on charles-cooper).")
        return
    d = json.load(open(p))
    print(json.dumps(d, indent=2))


def bullet(bench, counts):
    t = bench["runs"]["V4_fast/throughput"]["summary"]
    l = bench["runs"]["V4_fast/latency"]["summary"]
    allocs = [r["allocations.after_first_add"] for r in bench["runs"]["V4_fast/throughput"]["reps"]]
    if any(allocs):
        raise SystemExit("allocations after the first add are not 0, the bullet cannot say 'zero heap allocations'")
    n = counts["total"] / 1e6
    x = l["latency_all.p50_ns"]["median"]
    y = l["latency_all.p99_ns"]["median"]
    z = t["msgs_per_s_wall"]["median"] / 1e6
    print(f"Wrote a C++20 NASDAQ TotalView-ITCH 5.0 parser and full-depth order book replaying a full trading day ({n:.1f}M messages): "
          f"{x:.1f} ns/message median, {y:.1f} ns p99, {z:.1f}M messages/s single-threaded, "
          f"zero heap allocations on the hot path (GoogleTest, Google Benchmark, callgrind).")


def main():
    which = sys.argv[1] if len(sys.argv) > 1 else "all"
    bench, counts = load("bench_full_day.json"), load("counts_full_day.json")
    parts = {
        "results": lambda: results_table(bench), "conditions": lambda: conditions_table(bench),
        "per-type": lambda: per_type_table(bench), "counts": counts_table, "validation": validation_table,
        "micro": micro_table, "cooper": cooper_section, "bullet": lambda: bullet(bench, counts),
    }
    for name, fn in parts.items():
        if which in ("all", name):
            if which == "all":
                print(f"\n### {name}\n")
            fn()


if __name__ == "__main__":
    main()
