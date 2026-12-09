"""Independent single-stock order book in plain Python (stdlib only), written from the ITCH 5.0 spec.

It exists to check the C++ book on one stock without sharing any code with it: a dict of live orders and a dict of
price -> quantity per side. Slow (about 1M messages/s), so it is run once for AAPL, not in the test suite.

  python tools/aapl_book.py data/01302019.NASDAQ_ITCH50 --symbol AAPL --json results/aapl_python_book.json

Output: the order counts the spec milestone lists (created A+F+U, partial reductions, peak live, live at the end of
the file) and the state after exactly the first 50,000,000 messages (live orders, best bid, best ask).
"""
import argparse
import json
import mmap
import struct

FIFTY_M = 50_000_000


def run(path, symbol, snapshot_at=FIFTY_M):
    want = symbol.encode().ljust(8)
    f = open(path, "rb")
    mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    size = len(mm)
    unpack_h = struct.Struct(">H").unpack_from
    # offsets per spec: ref @11 (8); A/F side @19, shares @20, price @32; E/X shares @19; U new ref @19, shares @27, price @31
    unpack_q = struct.Struct(">Q").unpack_from
    unpack_i = struct.Struct(">I").unpack_from

    locate = None
    orders = {}  # ref -> [side, price, shares]
    levels = {"B": {}, "S": {}}
    created = {"A": 0, "F": 0, "U": 0}
    ended = {"D": 0, "U": 0, "reduce": 0}
    partial = 0
    peak = 0
    n = 0
    snap = None
    pos = 0

    def add(ref, side, price, shares):
        nonlocal peak
        orders[ref] = [side, price, shares]
        lv = levels[side]
        lv[price] = lv.get(price, 0) + shares
        if len(orders) > peak:
            peak = len(orders)

    def take(o, shares):
        lv = levels[o[0]]
        q = lv[o[1]] - shares
        if q:
            lv[o[1]] = q
        else:
            del lv[o[1]]

    while pos + 2 <= size:
        (length,) = unpack_h(mm, pos)
        if length == 0:
            break
        p = pos + 2
        pos = p + length
        n += 1
        t = mm[p]
        if t == 0x52:  # 'R'
            if locate is None and mm[p + 11:p + 19] == want:
                (locate,) = unpack_h(mm, p + 1)
        elif locate is not None and t in b"AFEXCDU":
            (loc,) = unpack_h(mm, p + 1)
            if loc == locate:
                if t == 0x41 or t == 0x46:  # A F
                    (ref,) = unpack_q(mm, p + 11)
                    add(ref, chr(mm[p + 19]), unpack_i(mm, p + 32)[0], unpack_i(mm, p + 20)[0])
                    created[chr(t)] += 1
                elif t == 0x55:  # U
                    (ref,) = unpack_q(mm, p + 11)
                    (new,) = unpack_q(mm, p + 19)
                    o = orders.pop(ref)
                    take(o, o[2])
                    ended["U"] += 1
                    add(new, o[0], unpack_i(mm, p + 31)[0], unpack_i(mm, p + 27)[0])
                    created["U"] += 1
                elif t == 0x44:  # D
                    (ref,) = unpack_q(mm, p + 11)
                    o = orders.pop(ref)
                    take(o, o[2])
                    ended["D"] += 1
                else:  # E C X: reduce by the message's shares at the order's resting price
                    (ref,) = unpack_q(mm, p + 11)
                    (sh,) = unpack_i(mm, p + 19)
                    o = orders[ref]
                    take(o, sh)
                    o[2] -= sh
                    if o[2] == 0:
                        del orders[ref]
                        ended["reduce"] += 1
                    else:
                        partial += 1
        if n == snapshot_at:
            bids, asks = levels["B"], levels["S"]
            snap = {
                "live_orders": len(orders),
                "best_bid": max(bids) / 1e4 if bids else None,
                "best_ask": min(asks) / 1e4 if asks else None,
            }
    return {
        "symbol": symbol,
        "locate": locate,
        "messages": n,
        "created_A": created["A"], "created_F": created["F"], "created_U": created["U"],
        "created_A_F_U": sum(created.values()),
        "ended_by_D": ended["D"], "ended_by_U": ended["U"], "ended_by_E_C_X": ended["reduce"],
        "partial_reductions": partial,
        "peak_live": peak,
        "live_at_end": len(orders),
        "after_first_50M_messages": snap,
    }


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--symbol", default="AAPL")
    ap.add_argument("--json")
    a = ap.parse_args()
    r = run(a.file, a.symbol)
    s = json.dumps(r, indent=2, sort_keys=True) + "\n"
    if a.json:
        open(a.json, "w").write(s)
    print(s, end="")
