#!/usr/bin/env python3
"""Batch driver for the QSanguosha headless simulation harness (-sim).

Plans N games up front (deterministic: profile + seed per game), runs them in
parallel worker processes of the sanitizer build, and writes everything
incrementally under the output directory so a run can be stopped and resumed:

  plan.jsonl      one line per job (job id, profile, first seed, count)
  games.jsonl     one line per finished/crashed/timed-out game
  batches.jsonl   one line per completed batch (counts, seed range, anomalies)
  logs/           raw merged stdout+stderr of every process with an anomaly

Usage:
  simdriver.py run  --exe build-asan/QSanguosha --out sim-out --games 10000 --jobs 3
  simdriver.py replay --exe ... --mode 08p --seed 123 [--flags "--2nd"]
"""

import argparse
import json
import os
import random
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from collections import Counter

IDENTITY_MODES = ["02p", "03p", "04p", "05p", "06p", "06pd", "07p", "08p",
                  "08pd", "08pz", "09p", "10p", "10pd", "10pz"]
SPECIAL_MODES = ["02_1v1", "06_3v3", "06_XMode", "04_1v3", "04_boss", "08_defense"]
SCENARIOS = ["guandu", "couple", "fancheng", "zombie_mode", "impasse_fight"]
MINI_SCENES = ["_mini_%d" % i for i in range(1, 50)]

GAMES_PER_JOB = 5
BATCH_JOBS = 40          # 40 jobs x 5 games = 200 games per batch


def make_profile(rng):
    """Pick one game configuration. Weights: identity modes dominate."""
    r = rng.random()
    if r < 0.18:
        # GodSalvation subset: identity games with forced/injected GodSalvation
        mode = rng.choice(IDENTITY_MODES)
        flags = ["--all-packages", "--gs-rate", "0.5"]
        if rng.random() < 0.25:
            flags.append("--2nd")
        return {"kind": "godsalvation", "mode": mode, "flags": flags}
    if r < 0.25:
        # Real client UI (MainWindow/RoomScene, offscreen) attached to the
        # in-process server, human seat on auto-play. Half with GodSalvation.
        mode = rng.choice(IDENTITY_MODES + ["02_1v1", "06_3v3", "04_1v3"])
        flags = ["--all-packages"]
        if rng.random() < 0.5:
            flags += ["--gs-rate", "0.5"]
        return {"kind": "gui", "mode": mode, "flags": flags, "gui": True}
    if r < 0.67:
        mode = rng.choice(IDENTITY_MODES)
        flags = ["--all-packages"]
        v = rng.random()
        if v < 0.2:
            flags.append("--2nd")
        elif v < 0.3:
            flags.append("--hegemony")
        return {"kind": "identity", "mode": mode, "flags": flags}
    if r < 0.77:
        mode = rng.choice(IDENTITY_MODES)
        # default ban list (what a fresh install plays with)
        return {"kind": "identity-default-packs", "mode": mode, "flags": []}
    if r < 0.90:
        mode = rng.choice(SPECIAL_MODES)
        return {"kind": "special", "mode": mode, "flags": ["--all-packages"]}
    if r < 0.96:
        return {"kind": "scenario", "mode": rng.choice(SCENARIOS), "flags": ["--all-packages"]}
    return {"kind": "mini", "mode": rng.choice(MINI_SCENES), "flags": []}


def make_plan(total_games, plan_seed=20261212, asan_rate=0.0):
    rng = random.Random(plan_seed)
    brng = random.Random(plan_seed + 1)   # build choice; independent of profiles
    jobs = []
    seed = 1
    jid = 0
    while jid * GAMES_PER_JOB < total_games:
        p = make_profile(rng)
        build = "asan" if brng.random() < asan_rate else "fast"
        jobs.append({"job": jid, "seed": seed, "count": GAMES_PER_JOB, "build": build, **p})
        seed += GAMES_PER_JOB
        jid += 1
    return jobs


# ---------------------------------------------------------------- parsing --

RE_START = re.compile(r"^SIM START seed=(\d+)")
RE_END = re.compile(r"^SIM END seed=(\d+) mode=(\S+) winner=(\S*) turns=(\d+) ms=(\d+) gs=(\d+) "
                    r"gs_forced=(\d+) gs_given=(\d+) gs_recover=(\d+) roommsg=(\d+) players=(.*)$")
RE_TIMEOUT = re.compile(r"^SIM TIMEOUT seed=(\d+)")
RE_UBSAN = re.compile(r"^(\S+?):(\d+):(\d+): runtime error: (.*)$")
RE_ASAN = re.compile(r"ERROR: (AddressSanitizer|LeakSanitizer|UndefinedBehaviorSanitizer): (\S+)")
RE_FRAME = re.compile(r"^\s*#(\d+) 0x[0-9a-f]+ in (.+?) (/\S+|\(\S+\))")
SRC_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))


def norm(s):
    s = re.sub(r"0x[0-9a-fA-F]+", "0x?", s)
    s = re.sub(r"\d+", "N", s)
    return s.strip()[:300]


def short_path(p):
    p = p.split(":")[0] if p.startswith("/") else p
    if p.startswith(SRC_ROOT):
        p = p[len(SRC_ROOT) + 1:]
    return p


def extract_anomalies(lines):
    """Return list of (category, signature, detail) found in a game's lines."""
    out = []
    roommsgs = set()
    i = 0
    n = len(lines)
    while i < n:
        line = lines[i]
        m = RE_ASAN.search(line)
        if m:
            kind = m.group(2)
            frames = []
            detail = [line]
            j = i + 1
            while j < n and len(detail) < 60:
                detail.append(lines[j])
                fm = RE_FRAME.match(lines[j])
                if fm and ("/work/src" in lines[j] or "/work/swig" in lines[j] or "/build-asan/" in lines[j]):
                    loc = fm.group(3)
                    frames.append("%s @ %s" % (fm.group(2)[:80], short_path(loc) + ":" + loc.split(":")[1] if loc.count(":") else loc))
                if lines[j].startswith("SUMMARY:"):
                    break
                j += 1
            sig = "%s: %s | %s" % (m.group(1), kind, " <- ".join(frames[:3]))
            out.append(("asan", sig, "\n".join(detail)))
            i = j + 1
            continue
        m = RE_UBSAN.match(line)
        if m:
            path = short_path(m.group(1))
            sig = "%s:%s: %s" % (path, m.group(2), norm(m.group(4)))
            detail = [line]
            j = i + 1
            while j < n and len(detail) < 25 and (lines[j].startswith("    #") or lines[j].startswith("0x") or "note:" in lines[j] or lines[j].startswith(" ")):
                detail.append(lines[j])
                j += 1
            out.append(("ubsan", sig, "\n".join(detail)))
            i = j
            continue
        if line.startswith("SIM ROOMMSG"):
            msg = line.split(" ", 3)[3] if line.count(" ") >= 3 else line
            roommsgs.add(msg)
            # Lua errors arrive as several writeToConsole calls: the error,
            # the C++ caller name, then the traceback. Attach the follow-ups
            # to the preceding message instead of making new signatures.
            if out and out[-1][0] == "lua" and (msg.startswith("stack traceback")
                                                or re.match(r"^[A-Za-z_]\w*$", msg)):
                c, sg, d = out[-1]
                out[-1] = (c, sg, (d + "\n" + line)[:4000])
            else:
                out.append(("lua", norm(msg), line[:2000]))
        elif line.startswith("SIM QT CBT ") or line.startswith("SIM QT LUABT "):
            # backtraces the harness prints right after a Qt message
            if out and out[-1][0] in ("qtwarning", "qtfatal"):
                c, sg, d = out[-1]
                out[-1] = (c, sg, (d + "\n" + line)[:6000])
        elif line.startswith("SIM QT "):
            cat = "qtfatal" if line.startswith("SIM QT FATAL") else "qtwarning"
            text = line[len("SIM QT "):]
            body = text.split(" ", 1)[1] if " " in text else text
            if cat == "qtwarning" and body in roommsgs:
                pass  # writeToConsole() also qWarning()s the same text
            else:
                out.append((cat, norm(text), line[:2000]))
        elif line.startswith("terminate called") or "Segmentation fault" in line:
            out.append(("crash", norm(line), line))
        i += 1
    return out


# ---------------------------------------------------------------- running --

class Runner:
    def __init__(self, args):
        self.args = args
        self.exes = {"fast": os.path.abspath(args.exe),
                     "asan": os.path.abspath(args.exe_asan or args.exe)}
        self.out = os.path.abspath(args.out)
        os.makedirs(os.path.join(self.out, "logs"), exist_ok=True)
        self.lock = threading.Lock()
        self.replays = Counter()

    def env(self, cfgdir):
        e = dict(os.environ)
        e["QT_HASH_SEED"] = "0"
        e["QT_QPA_PLATFORM"] = "offscreen"
        # Fresh, empty config per process: --all-packages persists BanPackages
        # through QSettings, so a shared directory leaks one job's package
        # set into concurrently running "default packs" jobs (non-replayable).
        e["XDG_CONFIG_HOME"] = cfgdir
        e["ASAN_OPTIONS"] = ("detect_leaks=0:halt_on_error=1:abort_on_error=0:"
                             "handle_abort=1:handle_segv=1:print_summary=1:"
                             "allocator_may_return_null=0:detect_stack_use_after_return=0")
        e["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=0:report_error_type=1"
        return e

    def sim_cmd(self, job, seed, count, extra=()):
        exe = self.exes[job.get("build", "fast")]
        wall = self.args.game_wall * (3 if job.get("build") == "asan" else 1)
        common = ["--seed", str(seed), "--timeout", str(self.args.game_timeout),
                  "--wall", str(wall)] + list(extra)
        if job.get("gui"):
            return [exe, "-simgui", "--mode", job["mode"],
                    "--port", str(20000 + seed % 30000)] + common + job["flags"]
        return [exe, "-sim", "--mode", job["mode"], "--count", str(count)] + common + job["flags"]

    def gdb_replay(self, job, start, count, tag):
        """Re-run the failing process from its first seed under gdb (ptrace attach
        is not available here, launching is). The harness raises SIGTRAP on a
        timeout with --trap-on-timeout; crashes stop on their own signal."""
        cmd = ["gdb", "-batch", "-nx", "-ex", "set pagination off", "-ex", "set confirm off",
               "-ex", "handle SIGPIPE SIGUSR1 SIGUSR2 SIG32 SIG33 SIG34 nostop noprint pass",
               "-ex", "run", "-ex", "info program", "-ex", "thread apply all bt 40",
               "-ex", "kill", "--args"] + self.sim_cmd(job, start, count, ["--trap-on-timeout"])
        logpath = os.path.join(self.out, "logs", "job%05d-%s-gdb-%d.log" % (job["job"], tag, start))
        wall = self.args.game_wall * (3 if job.get("build") == "asan" else 1)
        cfgdir = tempfile.mkdtemp(prefix="qsgs-sim-cfg-")
        env = self.env(cfgdir)
        env["ASAN_OPTIONS"] = env["ASAN_OPTIONS"].replace("abort_on_error=0", "abort_on_error=1")
        try:
            with open(logpath, "wb") as logf:
                subprocess.run(cmd, cwd=SRC_ROOT, env=env, stdout=logf, stderr=subprocess.STDOUT,
                               stdin=subprocess.DEVNULL, timeout=count * wall + 600)
        except subprocess.TimeoutExpired:
            pass
        shutil.rmtree(cfgdir, ignore_errors=True)
        with open(logpath, "rb") as f:
            text = f.read().decode("utf-8", "replace")
        m = re.search(r"(?:received|terminated with|stopped with) signal (\w+)", text)
        return {"cmd": "simdriver replay: -%s --mode %s --seed %d --count %d" % (
                    "simgui" if job.get("gui") else "sim", job["mode"], start, count),
                "signal": m.group(1) if m else None,
                "log": os.path.relpath(logpath, self.out),
                "bt": text[text.find("Thread "):][:30000] if m else text[-3000:]}

    def run_process(self, job, seed, count, tag):
        exe = self.exes[job.get("build", "fast")]
        wall = self.args.game_wall * (3 if job.get("build") == "asan" else 1)
        common = ["--seed", str(seed), "--timeout", str(self.args.game_timeout),
                  "--wall", str(wall)]
        cmd = self.sim_cmd(job, seed, count)
        logpath = os.path.join(self.out, "logs", "job%05d-%s-%d.log" % (job["job"], tag, seed))
        t0 = time.time()
        cfgdir = tempfile.mkdtemp(prefix="qsgs-sim-cfg-")
        with open(logpath, "wb") as logf:
            p = subprocess.Popen(cmd, cwd=SRC_ROOT, env=self.env(cfgdir), stdout=logf,
                                 stderr=subprocess.STDOUT, preexec_fn=os.setsid)
            hard = count * wall + 300
            stacks = None
            while True:
                try:
                    p.wait(timeout=2)
                    break
                except subprocess.TimeoutExpired:
                    pass
                elapsed = time.time() - t0
                if elapsed > hard:
                    stacks = "(driver hard limit hit after %d s; process killed)" % elapsed
                    os.killpg(p.pid, signal.SIGKILL)
                    p.wait()
                    break
        shutil.rmtree(cfgdir, ignore_errors=True)
        with open(logpath, "rb") as f:
            text = f.read().decode("utf-8", "replace")
        if stacks:
            text += "\nSIM DRIVER STACKS\n" + stacks
            with open(logpath, "a", encoding="utf-8") as f:
                f.write("\nSIM DRIVER STACKS\n" + stacks)
        return p.returncode, text, logpath, time.time() - t0

    def run_job(self, job):
        """Run all games of a job, restarting after a crash. Returns game records."""
        records = []
        seed = job["seed"]
        end = job["seed"] + job["count"]
        attempt = 0
        while seed < end:
            n = 1 if job.get("gui") else end - seed
            attempt_start = seed
            rc, text, logpath, secs = self.run_process(job, seed, n, "a%d" % attempt)
            attempt += 1
            lines = text.splitlines()
            # split lines per game
            cur = None
            pre = []
            per_game = {}
            order = []
            for ln in lines:
                m = RE_START.match(ln)
                if m:
                    cur = int(m.group(1))
                    per_game[cur] = []
                    order.append(cur)
                    continue
                if cur is None:
                    pre.append(ln)
                else:
                    per_game[cur].append(ln)
            keep_log = False
            if not order:
                # died before first game started
                anomalies = extract_anomalies(pre)
                records.append(self.record(job, seed, "startup-failure", rc, None, anomalies, logpath))
                keep_log = True
                seed += 1
            for s in order:
                glines = per_game[s]
                endm = None
                timeout = False
                for ln in glines:
                    m = RE_END.match(ln)
                    if m:
                        endm = m
                    if RE_TIMEOUT.match(ln):
                        timeout = True
                anomalies = extract_anomalies((pre if s == order[0] else []) + glines)
                if endm:
                    status = "ok"
                elif timeout:
                    status = "timeout"
                    st = text.split("SIM DRIVER STACKS", 1)
                    anomalies.append(("timeout", "TIMEOUT %s" % job["mode"], (st[1] if len(st) > 1 else "")[:30000]))
                else:
                    status = "crash"
                    if not any(a[0] in ("asan", "qtfatal", "crash") for a in anomalies):
                        tail = "\n".join(glines[-40:])
                        anomalies.append(("crash", "exit %s (no sanitizer report)" % rc, tail))
                if status != "ok" or anomalies:
                    keep_log = True
                rec = self.record(job, s, status, rc, endm, anomalies, logpath)
                rec["replay_start"] = attempt_start   # games run in one process; replay from here
                if status in ("crash", "timeout") and self.want_replay(job, anomalies):
                    rec["gdb"] = self.gdb_replay(job, attempt_start, s - attempt_start + 1, "a%d" % (attempt - 1))
                records.append(rec)
                seed = s + 1
            if not keep_log:
                os.unlink(logpath)
        return records

    def want_replay(self, job, anomalies):
        if self.args.no_gdb_replay:
            return False
        key = (job["mode"], anomalies[0][1] if anomalies else "?")
        with self.lock:
            self.replays[key] += 1
            return self.replays[key] <= 2

    def record(self, job, seed, status, rc, endm, anomalies, logpath):
        rec = {"job": job["job"], "seed": seed, "mode": job["mode"], "kind": job["kind"],
               "build": job.get("build", "fast"), "gui": bool(job.get("gui")),
               "flags": job["flags"], "status": status, "rc": rc, "log": os.path.relpath(logpath, self.out)}
        if endm:
            rec.update({"winner": endm.group(3), "turns": int(endm.group(4)), "ms": int(endm.group(5)),
                        "gs": int(endm.group(6)), "gs_forced": int(endm.group(7)),
                        "gs_given": int(endm.group(8)), "gs_recover": int(endm.group(9)),
                        "players": endm.group(11)})
        rec["anomalies"] = [{"cat": c, "sig": s, "detail": d[:20000]} for c, s, d in anomalies]
        return rec

    def run(self):
        plan_path = os.path.join(self.out, "plan.jsonl")
        if os.path.exists(plan_path):
            jobs = [json.loads(l) for l in open(plan_path)]
        else:
            jobs = make_plan(self.args.games, asan_rate=self.args.asan_rate)
            with open(plan_path, "w") as f:
                for j in jobs:
                    f.write(json.dumps(j) + "\n")
        done_jobs = set()
        games_path = os.path.join(self.out, "games.jsonl")
        if os.path.exists(games_path):
            for l in open(games_path):
                done_jobs.add(json.loads(l)["job"])
        batches_path = os.path.join(self.out, "batches.jsonl")
        nb = (len(jobs) + BATCH_JOBS - 1) // BATCH_JOBS
        for b in range(nb):
            if self.args.max_batches and b >= self.args.max_batches:
                break
            bjobs = [j for j in jobs[b * BATCH_JOBS:(b + 1) * BATCH_JOBS] if j["job"] not in done_jobs]
            if not bjobs:
                continue
            t0 = time.time()
            recs = []
            with ThreadPoolExecutor(max_workers=self.args.jobs) as ex:
                for fut in as_completed([ex.submit(self.run_job, j) for j in bjobs]):
                    r = fut.result()
                    recs.extend(r)
                    with self.lock, open(games_path, "a") as f:
                        for rec in r:
                            f.write(json.dumps(rec, ensure_ascii=False) + "\n")
            secs = time.time() - t0
            summary = {
                "batch": b, "seed_first": min(j["seed"] for j in bjobs),
                "seed_last": max(j["seed"] + j["count"] - 1 for j in bjobs),
                "games": len(recs), "ok": sum(r["status"] == "ok" for r in recs),
                "crash": sum(r["status"] == "crash" for r in recs),
                "timeout": sum(r["status"] == "timeout" for r in recs),
                "startup_failure": sum(r["status"] == "startup-failure" for r in recs),
                "asan": sum(any(a["cat"] == "asan" for a in r["anomalies"]) for r in recs),
                "ubsan_games": sum(any(a["cat"] == "ubsan" for a in r["anomalies"]) for r in recs),
                "lua_games": sum(any(a["cat"] == "lua" for a in r["anomalies"]) for r in recs),
                "gs_resolved": sum(r.get("gs", 0) for r in recs),
                "seconds": round(secs, 1), "games_per_min": round(len(recs) / secs * 60, 2),
                "jobs_parallel": self.args.jobs, "finished_at": time.strftime("%Y-%m-%d %H:%M:%S"),
                "head": subprocess.run(["git", "rev-parse", "--short", "HEAD"], cwd=SRC_ROOT,
                                       capture_output=True, text=True).stdout.strip(),
            }
            with open(batches_path, "a") as f:
                f.write(json.dumps(summary) + "\n")
            print(json.dumps(summary), flush=True)


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("--exe", required=True)
    r.add_argument("--out", required=True)
    r.add_argument("--games", type=int, default=10000)
    r.add_argument("--jobs", type=int, default=3)
    r.add_argument("--exe-asan", default=None, help="sanitizer build for jobs planned as asan")
    r.add_argument("--asan-rate", type=float, default=0.0, help="share of jobs run on --exe-asan")
    r.add_argument("--game-timeout", type=int, default=120, help="idle seconds before a game counts as hung")
    r.add_argument("--game-wall", type=int, default=1800, help="hard cap per game (x3 for asan)")
    r.add_argument("--max-batches", type=int, default=0)
    r.add_argument("--no-gdb-replay", action="store_true")
    p = sub.add_parser("plan")
    p.add_argument("--games", type=int, default=10000)
    p.add_argument("--asan-rate", type=float, default=0.0)
    a = ap.parse_args()
    if a.cmd == "run":
        Runner(a).run()
    elif a.cmd == "plan":
        from collections import Counter
        jobs = make_plan(a.games, asan_rate=a.asan_rate)
        print(Counter(j["kind"] for j in jobs))
        print(Counter(j["build"] for j in jobs))
        print(Counter(j["mode"] for j in jobs).most_common())


if __name__ == "__main__":
    main()
