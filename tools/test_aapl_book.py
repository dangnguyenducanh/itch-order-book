"""pytest for tools/aapl_book.py on a hand-built file: two stocks, every order type, known answers.

The bytes are built from the spec tables here, not taken from NASDAQ data. Expected numbers are worked out by hand
in the comments, so a wrong offset or a wrong book rule in the Python book changes a result.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
import aapl_book  # noqa: E402


def be(v, n):
    return v.to_bytes(n, "big")


def hdr(t, loc, ts=1):
    return t.encode() + be(loc, 2) + be(0, 2) + be(ts, 6)


def frame(p):
    return be(len(p), 2) + p


def add(loc, ref, side, shares, price, t="A"):
    body = hdr(t, loc) + be(ref, 8) + side.encode() + be(shares, 4) + b"XXXXXXXX" + be(price, 4)
    return body + (b"GSCO" if t == "F" else b"")  # F carries a 4-byte attribution after the price


def exe(loc, ref, shares):  # E
    return hdr("E", loc) + be(ref, 8) + be(shares, 4) + be(9, 8)


def cancel(loc, ref, shares):  # X
    return hdr("X", loc) + be(ref, 8) + be(shares, 4)


def delete(loc, ref):
    return hdr("D", loc) + be(ref, 8)


def repl(loc, ref, new, shares, price):
    return hdr("U", loc) + be(ref, 8) + be(new, 8) + be(shares, 4) + be(price, 4)


def directory(loc, name):
    return hdr("R", loc) + name.ljust(8).encode() + b"QN" + be(100, 4) + b"YC" + b"Z ".ljust(2) + b"PNN1N" + be(0, 4) + b"N"


def build(tmp_path):
    L, O = 5, 6  # our stock and another one that must be ignored
    msgs = [
        directory(O, "OTHER"), directory(L, "AAPL"),
        add(L, 1, "B", 100, 1000000),            # live 1
        add(L, 2, "B", 50, 1000000),             # live 2, level 1000000 has 150
        add(O, 3, "B", 999, 1),                  # other stock: ignored
        add(L, 4, "S", 70, 1000100, t="F"),      # live 3
        exe(L, 1, 30),                           # partial: 1 has 70
        cancel(L, 2, 20),                        # partial: 2 has 30
        repl(L, 1, 7, 90, 1000200),              # 1 ends by U, 7 created (bid at 100.0200): live 3
        exe(L, 4, 70),                           # 4 ends by reduction: live 2
        delete(L, 2),                            # 2 ends by D: live 1
        exe(O, 3, 999),                          # other stock
        delete(L, 7),                            # live 0
    ]
    f = tmp_path / "t.itch"
    f.write_bytes(b"".join(frame(m) for m in msgs))
    return str(f), len(msgs)


def test_counts_and_final_state(tmp_path):
    path, n = build(tmp_path)
    r = aapl_book.run(path, "AAPL", snapshot_at=9)  # after the 9th message: just after the replace
    assert r["locate"] == 5
    assert r["messages"] == n
    assert (r["created_A"], r["created_F"], r["created_U"]) == (2, 1, 1)
    assert r["created_A_F_U"] == 4
    assert r["partial_reductions"] == 2        # E 30 of 100, X 20 of 50
    assert r["ended_by_U"] == 1 and r["ended_by_D"] == 2 and r["ended_by_E_C_X"] == 1
    assert r["peak_live"] == 3
    assert r["live_at_end"] == 0
    # created == ended + live at the end
    assert r["created_A_F_U"] == r["ended_by_U"] + r["ended_by_D"] + r["ended_by_E_C_X"] + r["live_at_end"]


def test_snapshot_state(tmp_path):
    path, _ = build(tmp_path)
    # frames: 1 R(O), 2 R(L), 3 add1, 4 add2, 5 add other, 6 add4, 7 exe1, 8 cancel2, 9 repl1->7
    snap = aapl_book.run(path, "AAPL", snapshot_at=9)["after_first_50M_messages"]
    assert snap["live_orders"] == 3  # orders 2 (30 left), 4 (70), 7 (90)
    assert snap["best_bid"] == 100.02  # order 7 replaced order 1 at a higher bid
    assert snap["best_ask"] == 100.01
