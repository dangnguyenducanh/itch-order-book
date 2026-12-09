#!/usr/bin/env python3
"""Run itch_bench configurations in interleaved repetitions and write one JSON with every rep and the medians.

    bench_matrix.py --out results/bench_full_day.json --reps 5 --core 2 \
        --run V4_fast:build-perf/itch_bench_final:fast:throughput \
        --run V4_fast:build-perf/itch_bench_final:fast:latency  ...

Each --run is NAME:BINARY:VARIANT:MODE or NAME:BINARY:VARIANT:MODE:EXTRA where EXTRA is a space separated list of
extra itch_bench arguments for that run only (for example "--lookahead 0"). Interleaved means: rep 1 runs every configuration once in the order given,
then rep 2, and so on (A B C A B C ...), so slow drift of the host hits every configuration alike (SPEC 3.4).
Before each run the page cache is topped up with `cat` if less than 97% of the file is resident (the host evicts
pages quickly); the resident share seen by the program itself is in every rep as file_resident_pct_start.

The JSON is rewritten after every rep, so a killed job keeps what it measured.
"""
import argparse
import json
import os
import statistics
import subprocess
import sys
import time


def flatten(d, prefix=""):
    out = {}
    for k, v in d.items():
        key = prefix + k
        if isinstance(v, dict):
            out.update(flatten(v, key + "."))
        elif isinstance(v, bool):
            out[key] = int(v)
        elif isinstance(v, (int, float)):
            out[key] = v
    return out


def resident_fraction(path):
    try:
        r = subprocess.run(["fincore", "-b", "-n", "-o", "RES,SIZE", path], capture_output=True, text=True, check=True)
        res, size = r.stdout.split()
        return int(res) / int(size)
    except Exception:
        return 0.0


def warm(path):
    if resident_fraction(path) < 0.97:
        t = time.time()
        with open(path, "rb") as f:
            while f.read(1 << 24):
                pass
        print(f"  warmed page cache in {time.time() - t:.0f} s", flush=True)


def summarize(reps):
    """reps: list of flattened dicts. Returns {key: {median, min, max}} for every numeric key."""
    keys = sorted(set().union(*[r.keys() for r in reps]))
    out = {}
    for k in keys:
        vals = [r[k] for r in reps if k in r and isinstance(r[k], (int, float))]
        if not vals:
            continue
        out[k] = {"median": statistics.median(vals), "min": min(vals), "max": max(vals), "n": len(vals)}
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", default="data/01302019.NASDAQ_ITCH50")
    ap.add_argument("--out", required=True)
    ap.add_argument("--reps", type=int, default=5)
    ap.add_argument("--core", default="2")
    ap.add_argument("--limit", type=int, default=0, help="messages per run (0 = the whole file)")
    ap.add_argument("--hist-dir", default="", help="keep per-rep latency histogram CSVs here")
    ap.add_argument("--run", action="append", required=True)
    ap.add_argument("--extra", default="", help="extra itch_bench arguments, space separated")
    a = ap.parse_args()

    runs = []
    for spec in a.run:
        name, binary, variant, mode, *rest = spec.split(":")
        runs.append({"name": name, "binary": binary, "variant": variant, "mode": mode, "extra": rest[0] if rest else ""})
    os.makedirs(os.path.dirname(a.out) or ".", exist_ok=True)
    if a.hist_dir:
        os.makedirs(a.hist_dir, exist_ok=True)
    env = dict(os.environ, CUDA_VISIBLE_DEVICES="")

    results = {r["name"] + "/" + r["mode"]: {"config": r, "reps": []} for r in runs}
    started = time.strftime("%Y-%m-%d %H:%M:%S")
    for rep in range(1, a.reps + 1):
        for r in runs:
            key = r["name"] + "/" + r["mode"]
            print(f"rep {rep}/{a.reps} {key}", flush=True)
            warm(a.data)
            tmp = f"{a.out}.tmp_{rep}_{r['name']}_{r['mode']}.json"
            hist = ""
            if r["mode"] == "latency" and a.hist_dir:
                hist = os.path.join(a.hist_dir, f"rep{rep}_{r['name']}.csv")
            cmd = ["taskset", "-c", a.core, r["binary"], a.data, "--variant", r["variant"], "--mode", r["mode"], "--json", tmp]
            if a.limit:
                cmd += ["--limit", str(a.limit)]
            if hist:
                cmd += ["--hist-csv", hist]
            cmd += a.extra.split() + r["extra"].split()
            p = subprocess.run(cmd, env=env, capture_output=True, text=True)
            if p.returncode != 0:
                print("FAILED:", p.stderr[-500:], flush=True)
                results[key]["reps"].append({"failed": True, "stderr": p.stderr[-500:]})
                continue
            print("  " + p.stderr.strip().splitlines()[-1], flush=True)
            with open(tmp) as f:
                j = json.load(f)
            os.remove(tmp)
            flat = flatten(j)
            flat["load1_start"] = float(j["load_avg_start"].split()[0].replace(",", "."))
            flat["load1_end"] = float(j["load_avg_end"].split()[0].replace(",", "."))
            flat["rep"] = rep
            if hist:
                flat["hist_csv"] = hist
            results[key]["reps"].append(flat)
        write(a, results, started)
    write(a, results, started)


def write(a, results, started):
    out = {"started": started, "finished": time.strftime("%Y-%m-%d %H:%M:%S"), "reps_requested": a.reps,
           "core": a.core, "data": a.data, "limit": a.limit,
           "note": "interleaved reps; medians over the reps that ran", "runs": {}}
    for key, v in results.items():
        good = [r for r in v["reps"] if not r.get("failed")]
        entry = {"config": v["config"], "reps": [{k: x for k, x in r.items() if k != "hist_csv"} for r in v["reps"]],
                 "n_ok": len(good), "summary": summarize(good) if good else {}}
        # the histogram CSV of the rep whose p50 is closest to the median p50 is the representative one
        if good and "latency_all.p50_ns" in good[0] and any(r.get("hist_csv") for r in good):
            med = entry["summary"]["latency_all.p50_ns"]["median"]
            best = min(good, key=lambda r: abs(r["latency_all.p50_ns"] - med))
            entry["representative_hist_csv"] = best.get("hist_csv")
        out["runs"][key] = entry
    tmp = a.out + ".part"
    with open(tmp, "w") as f:
        json.dump(out, f, indent=1, sort_keys=True)
    os.replace(tmp, a.out)


if __name__ == "__main__":
    sys.exit(main())
