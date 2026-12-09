#!/usr/bin/env python3
"""Latency histogram plot (the key plot) and the per-variant histogram CSVs, from results/bench_full_day.json.

    plot_latency.py [--json results/bench_full_day.json] [--out-dir results]

For every latency run it copies the histogram CSV of the repetition whose p50 is closest to the median p50 to
results/latency_hist_<variant>.csv, and draws V2 (std::map reference book) against V4 (final fast book) on log-log axes:
per-message latency in ns on x, number of messages on y (log-spaced bins), vertical lines at p50, p99 and p99.9 of V4.
The timer overhead (rdtsc + lfence pair, p50) is included in every number; it is printed in the caption.
"""
import argparse
import csv
import json
import os
import shutil

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np


def load_hist(path):
    ticks, counts = [], []
    with open(path) as f:
        for row in csv.DictReader(f):
            ticks.append(int(row["ticks"]))
            counts.append(int(row["all"]))
    return np.array(ticks), np.array(counts)


def log_bins(ns, counts, per_decade=40):
    ns = np.maximum(ns, 0.1)
    edges = 10 ** np.arange(np.log10(0.1), np.log10(ns.max()) + 1.0 / per_decade, 1.0 / per_decade)
    idx = np.clip(np.searchsorted(edges, ns, side="right") - 1, 0, len(edges) - 2)
    sums = np.bincount(idx, weights=counts, minlength=len(edges) - 1)
    centers = np.sqrt(edges[:-1] * edges[1:])
    keep = sums > 0
    return centers[keep], sums[keep]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", default="results/bench_full_day.json")
    ap.add_argument("--out-dir", default="results")
    a = ap.parse_args()
    with open(a.json) as f:
        data = json.load(f)
    hist = {}
    for key, run in data["runs"].items():
        name, mode = key.split("/")
        csv_path = run.get("representative_hist_csv")
        if mode != "latency" or not csv_path or not os.path.exists(csv_path):
            continue
        dst = os.path.join(a.out_dir, f"latency_hist_{name}.csv")
        shutil.copyfile(csv_path, dst)
        s = run["summary"]
        hist[name] = {"csv": dst, "hz": s["tsc_hz"]["median"], "p50": s["latency_all.p50_ns"]["median"],
                      "p99": s["latency_all.p99_ns"]["median"], "p999": s["latency_all.p999_ns"]["median"],
                      "overhead": s["timer_overhead_p50_ns"]["median"], "n": s["latency_all.count"]["median"],
                      "reps": run["n_ok"]}
        print(f"{name}: copied {csv_path} -> {dst}")
    if "V4_fast" not in hist:
        print("no V4_fast latency histogram: no plot")
        return
    fig, ax = plt.subplots(figsize=(8.4, 5.0), dpi=130)
    colors = {"V2_ref_book": "#c0504d", "V4_fast": "#1f5fa8"}
    labels = {"V2_ref_book": "V2 std::map reference book", "V4_fast": "V4 final fast book"}
    for name in ("V2_ref_book", "V4_fast"):
        if name not in hist:
            continue
        h = hist[name]
        ticks, counts = load_hist(h["csv"])
        x, y = log_bins(ticks * 1e9 / h["hz"], counts)
        ax.plot(x, y, color=colors[name], lw=1.4, label=labels[name])
    h4 = hist["V4_fast"]
    for q, lab, ls in (("p50", "p50", "-"), ("p99", "p99", "--"), ("p999", "p99.9", ":")):
        ax.axvline(h4[q], color=colors["V4_fast"], ls=ls, lw=0.9, alpha=0.8)
        ax.text(h4[q] * 1.04, 2e2, f"{lab} {h4[q]:.0f} ns", rotation=90, va="bottom", fontsize=7.5, color=colors["V4_fast"])
    ax.set_xscale("log")
    ax.set_yscale("log")
    ax.set_xlabel("per-message latency (ns, rdtsc timer overhead included)")
    ax.set_ylabel("messages (log-spaced bins, 40 per decade)")
    ax.set_title("ITCH 5.0 full day (368,366,634 messages), one core: latency per message")
    ax.legend(frameon=False)
    ax.grid(True, which="major", alpha=0.25)
    cap = (f"timer overhead p50 {h4['overhead']:.1f} ns (not subtracted). median of {h4['reps']} reps, core 2 pinned, "
           f"shared host (see results/bench_full_day.json for load).")
    fig.text(0.01, 0.005, cap, fontsize=6.5, color="#555")
    fig.tight_layout(rect=(0, 0.02, 1, 1))
    out = os.path.join(a.out_dir, "latency_hist.png")
    fig.savefig(out)
    print("wrote", out)


if __name__ == "__main__":
    main()
