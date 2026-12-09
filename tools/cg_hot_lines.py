#!/usr/bin/env python3
"""Keep only the hot lines of a `callgrind_annotate --auto=yes` listing (read from stdin, write to stdout).

A line is kept when it carries at least 1% of all instructions (Ir) or at least 3% of the simulated last-level data
read misses (DLmr) or of the mispredicted conditional branches (Bcm); with `--show=Ir,D1mr,DLmr,Bcm` those are the
first, third and fourth columns. Source file headers are kept so a line can be placed. Column format: `N (p%)`.
"""
import re
import sys

PCT = re.compile(r"\(\s*([0-9.]+)%\)")
for line in sys.stdin:
    if line.startswith("-- Auto-annotated source"):
        print()
        print(line.rstrip())
        continue
    p = [float(x) for x in PCT.findall(line[:160])]
    if len(p) >= 4 and (p[0] >= 1.0 or p[2] >= 3.0 or p[3] >= 3.0):
        # shorten the long absolute paths and template names that callgrind prints for inlined calls
        s = re.sub(r"/home/[^ ]*?/itch-order-book/", "", line.rstrip())
        s = s.replace("itch::Books<itch::LinearScan, true>", "Books").replace("itch::OrderMap<true>", "OrderMap")
        print(s[:230])
