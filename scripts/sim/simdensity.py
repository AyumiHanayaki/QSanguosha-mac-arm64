#!/usr/bin/env python3
"""New-anomaly-signature density per N finished games (proxy for bug density).

Usage: simdensity.py OUTDIR [--step 250]

Games are taken in games.jsonl order (completion order). A signature is
"new" the first time it appears. Severity class is a mechanical first guess
from the anomaly category; the report assigns final S1-S4 by hand.
"""
import argparse
import json
import os
import re
from collections import OrderedDict

CLASS = {"asan": "S1", "qtfatal": "S1", "crash": "S1", "timeout": "S1",
         "startup-failure": "S1", "ubsan": "S1/S2", "lua": "S3/S4", "qtwarning": "S4"}
DIAG = re.compile(r"^(stack traceback|Pindian card for .* not found)")


def klass(cat, sig):
    if cat == "lua" and DIAG.match(sig):
        return "S4"
    return CLASS.get(cat, "?")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--step", type=int, default=250)
    a = ap.parse_args()
    seen = OrderedDict()
    rows = []
    bucket = {}
    n = 0
    for line in open(os.path.join(a.out, "games.jsonl")):
        g = json.loads(line)
        n += 1
        for an in g["anomalies"]:
            key = (an["cat"], an["sig"])
            if key not in seen:
                k = klass(*key)
                seen[key] = (n, g["mode"], g["seed"], g["build"], g["gui"], k)
                bucket[k] = bucket.get(k, 0) + 1
        if n % a.step == 0:
            rows.append((n, dict(bucket)))
            bucket = {}
    if bucket or n % a.step:
        rows.append((n, dict(bucket)))
    print("games  new-signatures-by-class")
    for n_, b in rows:
        print("%5d  %s" % (n_, " ".join("%s=%d" % kv for kv in sorted(b.items())) or "-"))
    print("\nfirst seen (game#, mode, seed, build, gui, class, cat, sig):")
    for (cat, sig), (n_, mode, seed, build, gui, k) in seen.items():
        print("%5d %-12s %6d %-4s %-5s %-5s %-9s %s" % (n_, mode, seed, build, gui, k, cat, sig[:110]))


if __name__ == "__main__":
    main()
