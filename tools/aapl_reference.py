"""Official AAPL prices for 2019-01-30, for the sanity check of the replayed book (SPEC M2).

Yahoo's daily bar is split-adjusted (the 4-for-1 split of 2020-08-31), so the prices are multiplied by 4 to get the
prices that traded on that day. Writes results/aapl_reference.json.

  python tools/aapl_reference.py [--out results/aapl_reference.json]
"""
import argparse
import json

import yfinance as yf

SPLIT = 4  # AAPL 4-for-1, effective 2020-08-31; the 7-for-1 of 2014 is already behind the 2019 bar


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="results/aapl_reference.json")
    a = ap.parse_args()
    df = yf.Ticker("AAPL").history(start="2019-01-30", end="2019-01-31", auto_adjust=False)
    if len(df) != 1:
        raise SystemExit(f"expected one daily bar for 2019-01-30, got {len(df)}")
    row = df.iloc[0]
    out = {
        "source": "Yahoo Finance via yfinance, auto_adjust=False, daily bar 2019-01-30",
        "split_factor_applied": SPLIT,
        "open": round(float(row["Open"]) * SPLIT, 2),
        "high": round(float(row["High"]) * SPLIT, 2),
        "low": round(float(row["Low"]) * SPLIT, 2),
        "close": round(float(row["Close"]) * SPLIT, 2),
    }
    with open(a.out, "w") as f:
        json.dump(out, f, indent=2)
        f.write("\n")
    print(json.dumps(out, indent=2))


if __name__ == "__main__":
    main()
