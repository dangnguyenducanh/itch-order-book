"""pytest for tools/itch_count.py on hand-built bytes (never real NASDAQ data).

Also runs the C++ `itch_count` on the same synthetic file when it has been built, and requires byte-identical
JSON: that is the same cross-check the real 10M-message run does, but on bytes where every field is known.
"""
import os
import subprocess
import sys

import pytest

sys.path.insert(0, os.path.dirname(__file__))
import itch_count as ic  # noqa: E402

CPP = os.environ.get("ITCH_COUNT_BIN") or os.path.join(os.path.dirname(__file__), "..", "build", "itch_count")
TS = (1 << 32) + 0x01020304  # more than 32 bits
LOC, TRK = 0x0A0B, 0x0C0D


def be(v, n):
    return v.to_bytes(n, "big")


def hdr(t, loc=LOC, ts=TS):
    return t.encode() + be(loc, 2) + be(TRK, 2) + be(ts, 6)


def alpha(s, n):
    return s.ljust(n).encode()


def frame(p):
    return be(len(p), 2) + p


def messages():
    """One message of each of the 23 types, with distinct field values, built from the spec tables."""
    return [
        hdr("S") + b"O",
        hdr("R") + alpha("AAPL", 8) + b"QN" + be(100, 4) + b"YC" + alpha("Z", 2) + b"PNN1N" + be(3, 4) + b"N",
        hdr("H") + alpha("MSFT", 8) + b"T " + alpha("LUDP", 4),
        hdr("Y") + alpha("TSLA", 8) + b"1",
        hdr("L") + alpha("GSCO", 4) + alpha("IBM", 8) + b"YNA",
        hdr("V") + be(1, 8) + be(2, 8) + be(3, 8),
        hdr("W") + b"2",
        hdr("K") + alpha("NEWCO", 8) + be(34200, 4) + b"A" + be(250000, 4),
        hdr("J") + alpha("AMD", 8) + be(1, 4) + be(2, 4) + be(3, 4) + be(4, 4),
        hdr("h") + alpha("NVDA", 8) + b"QH",
        hdr("A") + be(0x1122334455667788, 8) + b"B" + be(0xFEDCBA98, 4) + alpha("AAPL", 8) + be(2000000000, 4),
        hdr("F") + be(77, 8) + b"S" + be(500, 4) + alpha("MSFT", 8) + be(1234567, 4) + alpha("NITE", 4),
        hdr("E") + be(0x0A0B0C0D0E0F1011, 8) + be(300, 4) + be(0x7766554433221100, 8),
        hdr("C") + be(99, 8) + be(40, 4) + be(1234, 8) + b"Y" + be(1608300, 4),
        hdr("X") + be(5, 8) + be(25, 4),
        hdr("D") + be(0xFFFFFFFFFFFFFFFE, 8),
        hdr("U") + be(1001, 8) + be(1002, 8) + be(750, 4) + be(1608700, 4),
        hdr("P") + be(0, 8) + b"B" + be(100, 4) + alpha("SPY", 8) + be(2700000, 4) + be(424242, 8),
        hdr("Q") + be(0x0000000100000002, 8) + alpha("QQQ", 8) + be(1700000, 4) + be(31337, 8) + b"O",
        hdr("B") + be(555, 8),
        hdr("I") + be(1000, 8) + be(2000, 8) + b"B" + alpha("IWM", 8) + be(11, 4) + be(22, 4) + be(33, 4) + b"CL",
        hdr("N") + alpha("DIA", 8) + b"B",
        hdr("O") + alpha("DLCO", 8) + b"Y" + be(10, 4) + be(20, 4) + be(30, 4) + be(0x0000000200000001, 8) + be(40, 4) + be(50, 4),
        hdr("S", loc=0, ts=TS + 5) + b"C",
    ]


def write(tmp_path, payloads, tail=b""):
    p = tmp_path / "f.bin"
    p.write_bytes(b"".join(frame(m) for m in payloads) + tail)
    return str(p)


def test_every_type_has_its_spec_length():
    for m in messages():
        assert len(m) == ic.SIZE[chr(m[0])], chr(m[0])
    assert len(ic.SIZE) == 23


def test_counts_and_sums(tmp_path):
    r = ic.count(write(tmp_path, messages(), be(0, 2)))
    assert r["total"] == 24 and r["end_of_session"] and not r["truncated"]
    assert r["frame_length_mismatches"] == 0 and r["unknown_types"] == 0
    assert r["types"]["S"]["count"] == 2
    assert r["last_type"] == "S" and r["last_system_event"] == "C"
    a = r["types"]["A"]
    assert a["sum_ref"] == 0x1122334455667788 and a["sum_shares"] == 0xFEDCBA98 and a["sum_price"] == 2000000000
    assert a["sum_timestamp"] == TS and a["sum_locate"] == LOC
    u = r["types"]["U"]
    assert (u["sum_ref"], u["sum_new_ref"], u["sum_shares"], u["sum_price"]) == (1001, 1002, 750, 1608700)
    assert r["types"]["Q"]["sum_shares"] == 0x0000000100000002  # 8-byte shares
    assert r["types"]["C"]["sum_price"] == 1608300
    assert r["max_ref"] == 0x1122334455667788 and r["max_locate"] == LOC
    assert r["bytes"] == sum(2 + len(m) for m in messages()) + 2


def test_sum_wraps_mod_2_64(tmp_path):
    big = hdr("D") + be(0xFFFFFFFFFFFFFFFF, 8)
    r = ic.count(write(tmp_path, [big, big]))
    assert r["types"]["D"]["sum_ref"] == 0xFFFFFFFFFFFFFFFE


def test_bad_frames_are_counted_not_decoded(tmp_path):
    good = messages()[10]
    short_a = b"A" + b"\x7f" * 9
    r = ic.count(write(tmp_path, [good, short_a, b"Z12345", good]))
    assert (r["total"], r["frame_length_mismatches"], r["unknown_types"]) == (4, 1, 1)
    assert r["types"]["A"]["count"] == 2


def test_truncated_and_limit(tmp_path):
    ms = messages()
    path = write(tmp_path, ms, tail=frame(ms[10])[:20])
    r = ic.count(path)
    assert r["truncated"] and r["total"] == len(ms)
    assert ic.count(path, limit=3)["total"] == 3


def test_empty_file(tmp_path):
    p = tmp_path / "e.bin"
    p.write_bytes(b"")
    r = ic.count(str(p))
    assert r["total"] == 0 and r["types"] == {} and r["last_type"] is None


@pytest.mark.skipif(not os.path.exists(CPP), reason="build/itch_count not built")
def test_cpp_and_python_json_are_byte_identical(tmp_path):
    path = write(tmp_path, messages() + [messages()[10], messages()[16]], be(0, 2))
    py = ic.dumps(ic.count(path))
    cpp = subprocess.run([CPP, path, "--checksums"], capture_output=True, text=True, check=True).stdout
    assert cpp == py
    # a truncated tail and bad frames must also agree
    path2 = write(tmp_path, messages() + [b"A" + b"\x7f" * 9, b"Z12345"], tail=frame(messages()[10])[:20])
    assert subprocess.run([CPP, path2, "--checksums"], capture_output=True, text=True, check=True).stdout == ic.dumps(ic.count(path2))
