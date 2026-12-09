"""Checks the M2/M3 result files against the published reference values and the spec's acceptance rules.

Writes results/validation_book.json and prints a table. Two kinds of rows:
  - "check": a rule this project must satisfy (equality of two books, zero errors, caps). Failing one exits 1.
  - "published": a number from someone else's README. A mismatch is reported, never hidden, and does not fail the
    run: the explanation goes in PROGRESS.md.
Run from the repository root:  python tools/check_book_results.py
"""
import json
import sys

R = "results/"


def load(name):
    with open(R + name) as f:
        return json.load(f)


def main():
    fast, ref = load("aapl_book_summary.json"), load("aapl_book_summary_ref.json")
    f50, r50 = load("aapl_first50M.json"), load("aapl_first50M_ref.json")
    py = load("aapl_python_book.json")
    refpx = load("aapl_reference.json")
    allf, allr = load("book_stats_full_day.json"), load("book_stats_full_day_ref.json")
    d50, dfull = load("diff_first50M.json"), load("diff_full_day.json")

    rows = []

    def row(kind, name, expected, measured, ok):
        rows.append({"kind": kind, "name": name, "expected": expected, "measured": measured, "ok": bool(ok)})

    # ---- AAPL after 50,000,000 messages (published: intrepidkarthi/orderbook docs/ITCH.md section 6)
    for tag, d in (("fast", f50), ("reference", r50)):
        bbo = d["final_bbo"]
        row("published", f"AAPL after 50M messages, {tag}: live orders", 39387, d["orders"]["live_at_end"],
            d["orders"]["live_at_end"] == 39387)
        row("published", f"AAPL after 50M messages, {tag}: best bid / ask", "160.83 / 160.87",
            f"{bbo['bid']} / {bbo['ask']}", bbo["bid"] == "160.8300" and bbo["ask"] == "160.8700")
    pb = py["after_first_50M_messages"]
    row("check", "AAPL after 50M messages, independent Python book: live / bid / ask",
        "39387 / 160.83 / 160.87", f"{pb['live_orders']} / {pb['best_bid']} / {pb['best_ask']}",
        pb["live_orders"] == 39387 and pb["best_bid"] == 160.83 and pb["best_ask"] == 160.87)

    # ---- AAPL full day (published: VedantShuklaaa/lobster, "Pass 2 result")
    o = fast["orders"]
    row("published", "AAPL created orders A+F+U", 875930, o["created_A_F_U"], o["created_A_F_U"] == 875930)
    row("published", "AAPL partial reductions by E/C/X", 27684, o["partial_reductions"], o["partial_reductions"] == 27684)
    row("published", "AAPL peak live orders", 42768, o["peak_live"], o["peak_live"] == 42768)
    row("published", "AAPL live orders at end of file", 0, o["live_at_end"], o["live_at_end"] == 0)

    # ---- the three AAPL implementations must agree exactly
    keys = ("created_A_F_U", "partial_reductions", "peak_live", "live_at_end")
    row("check", "AAPL full day: fast book == reference book (orders block)", fast["orders"], ref["orders"],
        fast["orders"] == ref["orders"])
    row("check", "AAPL full day: fast book == independent Python book", {k: py[k] for k in keys},
        {k: o[k] for k in keys}, all(py[k] == o[k] for k in keys))
    row("check", "AAPL full day: fast book counters == reference book counters",
        "equal", "equal" if fast["counters"] == ref["counters"] else "different", fast["counters"] == ref["counters"])
    same_csv = open(R + "aapl_bbo.csv", "rb").read() == open(R + "aapl_bbo_ref.csv", "rb").read()
    row("check", "AAPL BBO CSV, fast vs reference book: byte-identical", "identical",
        "identical" if same_csv else "different", same_csv)

    # ---- sanity against the official day
    mid = fast["bbo_at_16:00"]["mid"]
    row("check", "AAPL mid at 16:00:00 within $0.10 of the official close", f"{refpx['close']} +- 0.10", mid,
        abs(mid - refpx["close"]) <= 0.10)
    m = fast["regular_session_mid"]
    row("check", "AAPL every 09:30-16:00 mid within [low - 0.50, high + 0.50]",
        f"[{refpx['low'] - 0.5:.2f}, {refpx['high'] + 0.5:.2f}]", f"[{m['min']}, {m['max']}]",
        m["min"] >= refpx["low"] - 0.5 and m["max"] <= refpx["high"] + 0.5)
    row("check", "AAPL locked/crossed while in state T", 0,
        fast["counters"]["locked_while_T"] + fast["counters"]["crossed_while_T"],
        fast["counters"]["locked_while_T"] + fast["counters"]["crossed_while_T"] == 0)

    # ---- all stocks, full day
    c, cons = allf["counters"], allf["conservation"]
    for k in ("unknown_ref", "over_reduction", "dup_add", "zero_shares", "bad_side", "bad_ref", "unknown_locate",
              "locate_mismatch", "unknown_types", "length_mismatch"):
        row("check", f"all stocks: {k}", 0, c[k], c[k] == 0)
    row("check", "all stocks: live orders at end of file", 0, cons["live_at_eof"], cons["live_at_eof"] == 0)
    row("check", "all stocks: stocks violating created = ended + live", 0, cons["stocks_violating"],
        cons["stocks_violating"] == 0)
    row("check", "all stocks: internal checks (level inconsistent / overflow / realloc)", "0 / 0 / 0",
        "{level_inconsistent} / {level_overflow} / {level_realloc}".format(**allf["internal_checks"]),
        all(v == 0 for v in allf["internal_checks"].values()))
    row("check", "all stocks: heap allocations from the first add to end of file", 0,
        allf["allocations"]["after_first_add"], allf["allocations"]["after_first_add"] == 0)
    row("check", "all stocks: peak RSS <= 6 GB", "<= 6291456 kB", allf["peak_rss_kb"], allf["peak_rss_kb"] <= 6 * 1024 * 1024)
    row("check", "all stocks: fast book counters == reference book counters", "equal",
        "equal" if allf["counters"] == allr["counters"] else "different", allf["counters"] == allr["counters"])
    row("check", "all stocks: fast book conservation == reference book conservation", "equal",
        "equal" if cons == allr["conservation"] else "different", cons == allr["conservation"])
    row("check", "differential, first 50M messages, every 1M: books equal", True, d50["equal"], d50["equal"])
    row("check", "differential, full day, every 1M and at end of file: books equal", True, dfull["equal"], dfull["equal"])
    row("report", "locked + crossed while T (all stocks; every event is in results/locked_crossed_events.csv)",
        "reported", c["locked_while_T"] + c["crossed_while_T"], True)

    width = max(len(r["name"]) for r in rows)
    for r in rows:
        tag = "ok  " if r["ok"] else ("DIFF" if r["kind"] == "published" else "FAIL")
        print(f"[{tag}] {r['kind']:9} {r['name']:{width}}  expected {r['expected']}  measured {r['measured']}")
    with open(R + "validation_book.json", "w") as f:
        json.dump(rows, f, indent=2, default=str)
        f.write("\n")
    bad = [r for r in rows if r["kind"] == "check" and not r["ok"]]
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
