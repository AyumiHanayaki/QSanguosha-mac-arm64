#!/usr/bin/env python3
"""Summarise a simdriver output directory: coverage and de-duplicated anomalies.

  simsummary.py sim-out [--markdown] [--top 60]

Anomaly signatures are grouped by (category, signature); for each group we
report how many games hit it, the status mix, and the first few
(build, mode, seed, flags) so any of them can be replayed with
  simdriver.py replay ...  or directly:
  QSanguosha -sim --mode <mode> --seed <seed> --count 1 <flags>
"""

import argparse
import json
import os
from collections import Counter, defaultdict

# Known third-party noise: Lua 5.2's own hash function relies on signed
# overflow (upstream Lua code, harmless in practice). Reported separately.
NOISE = ("src/lua/ltable.c:",)


def load(out):
    games = []
    with open(os.path.join(out, "games.jsonl"), encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line:
                games.append(json.loads(line))
    return games


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--top", type=int, default=80)
    a = ap.parse_args()
    games = load(a.out)

    st = Counter(g["status"] for g in games)
    print("games: %d  status: %s" % (len(games), dict(st)))
    print("build: %s  gui: %d" % (dict(Counter(g.get("build", "?") for g in games)),
                                  sum(1 for g in games if g.get("gui"))))
    print("kind: %s" % dict(Counter(g["kind"] for g in games)))
    modes = Counter(g["mode"] for g in games)
    print("modes (%d): %s" % (len(modes), ", ".join("%s:%d" % kv for kv in sorted(modes.items()))))
    ok = [g for g in games if g["status"] == "ok"]
    print("GodSalvation resolved: %d (forced virtual %d, real cards handed %d, HP recovered %d) in %d games with >=1"
          % (sum(g.get("gs", 0) for g in ok), sum(g.get("gs_forced", 0) for g in ok),
             sum(g.get("gs_given", 0) for g in ok), sum(g.get("gs_recover", 0) for g in ok),
             sum(1 for g in ok if g.get("gs", 0) > 0)))
    turncap = sum(1 for g in ok if g.get("winner") == ".")
    print("turn-cap draws (400 turns): %d" % turncap)
    gens = set()
    for g in ok:
        for p in (g.get("players") or "").split(","):
            for name in p.split(":")[0].split("/"):
                if name:
                    gens.add(name)
    print("distinct generals seen in finished games: %d" % len(gens))
    if ok:
        ms = sorted(g["ms"] for g in ok)
        print("game wall time ms: median %d  p90 %d  max %d" % (ms[len(ms) // 2], ms[int(len(ms) * 0.9)], ms[-1]))

    groups = defaultdict(list)
    for g in games:
        seen = set()
        for an in g["anomalies"]:
            key = (an["cat"], an["sig"])
            if key in seen:
                continue
            seen.add(key)
            groups[key].append(g)
    order = {"crash": 0, "asan": 1, "qtfatal": 2, "timeout": 3, "ubsan": 4, "lua": 5, "qtwarning": 6}
    keys = sorted(groups, key=lambda k: (order.get(k[0], 9), any(n in k[1] for n in NOISE), -len(groups[k])))
    print("\n%d distinct anomaly signatures" % len(keys))
    for k in keys[:a.top]:
        gl = groups[k]
        noise = " [third-party noise]" if any(n in k[1] for n in NOISE) else ""
        print("\n[%s] x%d games%s  status=%s" % (k[0], len(gl), noise, dict(Counter(x["status"] for x in gl))))
        print("   " + k[1][:300])
        for x in gl[:3]:
            # games of a job share one process; replay from the process's first seed
            start = x.get("replay_start", x["seed"])
            print("   replay: build=%s %s --mode %s --seed %d --count %d %s  (game seed %d, log %s)"
                  % (x.get("build", "fast"), "-simgui" if x.get("gui") else "-sim", x["mode"], start,
                     x["seed"] - start + 1, " ".join(x["flags"]), x["seed"], x["log"]))
            if x.get("gdb"):
                print("   gdb replay: signal=%s log=%s" % (x["gdb"].get("signal"), x["gdb"].get("log")))


if __name__ == "__main__":
    main()
