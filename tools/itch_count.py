#!/usr/bin/env python3
"""Independent ITCH 5.0 counter (stdlib only), the cross-check for the C++ `itch_count`.

Written from the spec tables (ITCH 5.0 section tables, BinaryFILE 1.00 section 1.1), not from the C++ code: it
reads fields with `int.from_bytes(buf[a:b], "big")` at byte ranges, where the C++ side uses memcpy + bswap at
constant offsets. If both agree on counts AND on per-type field sums, an offset or width bug would have to be
made identically in two different languages from two different reads of the spec.

    python tools/itch_count.py FILE [--limit N] [--json OUT]

The JSON is `json.dumps(obj, sort_keys=True, indent=2) + "\\n"`; the C++ tool writes the same bytes.
"""
import argparse
import json
import mmap
import sys

M64 = (1 << 64) - 1

# Payload length by type (spec tables). 23 types.
SIZE = {
    "S": 12, "R": 39, "H": 25, "Y": 20, "L": 26, "V": 35, "W": 12, "K": 28, "J": 35, "h": 21,
    "A": 36, "F": 40, "E": 31, "C": 36, "X": 23, "D": 19, "U": 35, "P": 44, "Q": 40, "B": 19,
    "I": 50, "N": 20, "O": 48,
}

# (field, start, end) byte ranges, spec offsets. Header: type@0, locate@1-2, tracking@3-4, timestamp@5-10.
REF = (11, 19)
FIELDS = {
    "A": {"ref": REF, "shares": (20, 24), "price": (32, 36)},
    "F": {"ref": REF, "shares": (20, 24), "price": (32, 36)},
    "E": {"ref": REF, "shares": (19, 23)},
    "C": {"ref": REF, "shares": (19, 23), "price": (32, 36)},  # execution price
    "X": {"ref": REF, "shares": (19, 23)},
    "D": {"ref": REF},
    "U": {"ref": REF, "new_ref": (19, 27), "shares": (27, 31), "price": (31, 35)},
    "P": {"ref": REF, "shares": (20, 24), "price": (32, 36)},
    "Q": {"shares": (11, 19), "price": (27, 31)},  # Cross Trade: 8-byte shares
}


def be(buf, a, b):
    return int.from_bytes(buf[a:b], "big")


def char_json(c):
    """Same rule as the C++ put_char: printable ASCII as itself, else 0xNN, None as null."""
    if c is None:
        return None
    if 0x21 <= c <= 0x7E and c not in (0x22, 0x5C):
        return chr(c)
    return "0x%02x" % c


def count(path, limit=None):
    total = mismatch = unknown = max_ref = max_locate = 0
    last_type = last_event = None
    types = {}
    with open(path, "rb") as f:
        size = f.seek(0, 2)
        mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) if size else b""
        pos = 0
        end_of_session = truncated = False
        while limit is None or total < limit:
            if pos + 2 > size:
                truncated = pos != size
                break
            ln = (mm[pos] << 8) | mm[pos + 1]
            if ln == 0:  # BinaryFILE 1.2: zero length = end of session
                end_of_session = True
                pos += 2
                break
            if pos + 2 + ln > size:
                truncated = True
                break
            m = mm[pos + 2: pos + 2 + ln]
            pos += 2 + ln
            total += 1
            t = m[0]
            last_type = t
            ch = chr(t)
            want = SIZE.get(ch)
            if want is None:
                unknown += 1
                continue
            if ln != want:
                mismatch += 1
                continue
            s = types.get(ch)
            if s is None:
                s = types[ch] = {"count": 0, "sum_locate": 0, "sum_timestamp": 0}
                for name in FIELDS.get(ch, {}):
                    s["sum_" + name] = 0
            s["count"] += 1
            loc = be(m, 1, 3)
            max_locate = max(max_locate, loc)
            s["sum_locate"] += loc
            s["sum_timestamp"] += be(m, 5, 11)
            for name, (a, b) in FIELDS.get(ch, {}).items():
                v = be(m, a, b)
                s["sum_" + name] += v
                # max ref = largest order reference created: A/F ref and U new ref
                if (ch in "AF" and name == "ref") or (ch == "U" and name == "new_ref"):
                    max_ref = max(max_ref, v)
            if ch == "S":
                last_event = m[11]
        if size:
            mm.close()
    for s in types.values():  # sums are mod 2^64, as unsigned wrap-around in C++
        for k in s:
            if k.startswith("sum_"):
                s[k] &= M64
    return {
        "bytes": pos,
        "end_of_session": end_of_session,
        "frame_length_mismatches": mismatch,
        "last_system_event": char_json(last_event),
        "last_type": char_json(last_type),
        "max_locate": max_locate,
        "max_ref": max_ref,
        "total": total,
        "truncated": truncated,
        "types": types,
        "unknown_types": unknown,
    }


def dumps(obj):
    return json.dumps(obj, sort_keys=True, indent=2) + "\n"


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("file")
    ap.add_argument("--limit", type=int, default=None)
    ap.add_argument("--json", default=None)
    a = ap.parse_args(argv)
    out = dumps(count(a.file, a.limit))
    if a.json:
        with open(a.json, "w") as f:
            f.write(out)
    else:
        sys.stdout.write(out)


if __name__ == "__main__":
    main()
