#!/usr/bin/env python3
"""The proof of the comparison the switch goes by: each line of the import that writes something is switched off, or writes its neighbour's
value, or puts at the front what goes at the end; and the comparison of v1 with v2 must then say so (engine_import_lines.py cuts the lines).

usage: engine_import_lines_test.py <engine made of the cut lines> <its lines.tsv> <app_engine_import_accept> <engine_import_accept.py> <nexus-switch>
                                   <scratch directory> [--table FILE] [--known FILE] [--only SOURCE[,SOURCE]] [--jobs N] [--fixtures a,b]

Compared as nexus-switch does it, with what its notices excuse. A line is red when the import refuses, does not end, or differs from v1 in
what is compared, over any of the made-up v1s; else it is green, and a blind spot. --known: the blind spots that are known, each with
its reason: `<source> <function> <what stands there> | <how> | <reason>`; one that is not in it fails the test, and so does one that is red now.
"""
import argparse
import collections
import concurrent.futures
import importlib.machinery
import importlib.util
import os
from pathlib import Path
import queue
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

p = argparse.ArgumentParser()
for one in ("engine", "lines", "accept", "count", "switch", "scratch"):
    p.add_argument(one)
p.add_argument("--table")
p.add_argument("--known")
p.add_argument("--only")
p.add_argument("--jobs", type=int, default=8)
p.add_argument("--fixtures", default="fixture,fixture-homes,fixture-live")
o = p.parse_args()

loader = importlib.machinery.SourceFileLoader("nexus_switch", o.switch)
switch = importlib.util.module_from_spec(importlib.util.spec_from_loader("nexus_switch", loader))
sys.dont_write_bytecode = True
loader.exec_module(switch)
switch.say = lambda *_a: None
LIMIT = 60


def run(words, **env):
    try:
        r = subprocess.run([str(w) for w in words], capture_output=True, text=True, errors="replace", timeout=LIMIT, env={**os.environ, **env})
    except subprocess.TimeoutExpired:
        return None, "", "it does not end"
    return r.returncode, r.stdout, r.stderr


class Compared(switch.Run):
    """The switch's own comparison, over a directory of this test's."""
    def __init__(self, room, came):
        self.s, self.v1, self.home, self.client, self.quiet = {"came": came}, str(room.v1), str(room.v1) + "-home", str(room.v1) + "-client", False
        self.room = room

    def count_v1(self, *how):
        return self.room.count(*how)

    def path(self, name):
        return str(self.room.at / name)


class Room:
    """One made-up v1 and what is imported from it, for one worker."""
    def __init__(self, at, made):
        self.at, self.v1, self.v2, self.made = at, at / "v1", at / "v2", made
        at.mkdir(parents=True)
        code, _out, err = run([o.accept, made, self.v1])
        assert code == 0, err
        self.more = [Path(str(self.v1) + tail) for tail in ("-home", "-client")]
        for d in self.more:
            d.mkdir(exist_ok=True)
        self.said = self.count()
        self.resolved = None

    def count(self, *how):
        code, out, err = run([sys.executable, "-I", o.count, self.v1, *self.more, "--quick", *how])
        assert code == 0, err
        return out

    def clear(self):
        for d in (self.v2, Path(str(self.v2) + "-vault-wrap")):
            shutil.rmtree(d, ignore_errors=True)

    def one(self, line=""):
        """What is seen of the import with `line` switched off: "" is nothing."""
        self.clear()
        env = {"NEXUS_IMPORT_LINE": line} if line else {"NEXUS_IMPORT_REACHED": str(self.at / "reached")}
        code, _out, err = run([o.engine, "import", "--from", self.v1, "--to", self.v2, "--home", self.more[0], "--client", self.more[1]], **env)
        if code != 0:
            return "stops: " + (err.strip().splitlines() or ["exit %s" % code])[-1][:160]
        code, out, err = run([o.accept, "counts", self.v2, "--quick"])
        if code != 0:
            return "v2 does not count: " + err.strip()[:160]
        came = [l.split("\t", 2)[1] + ": " + l.split("\t", 2)[2].replace(switch.CAME, "", 1)
                for l in (self.v2 / "import-receipt").read_text(errors="replace").splitlines() if l.startswith("notice\t") and switch.CAME in l]
        a, b = Compared(self, came).as_said(self.said.splitlines(), out.splitlines())
        if a != b:
            return "differs: " + ", ".join(dict.fromkeys(" ".join(l.split()[:1]) for l in [*(l for l in b if l not in a), *(l for l in a if l not in b)])) if set(a) != set(b) else "differs in order"
        code, _out, err = run([o.engine, "import", "--release-v1", "--from", self.v1, "--to", self.v2], **env)
        if code != 0:
            return "the release stops: " + (err.strip().splitlines() or ["exit %s" % code])[-1][:160]
        code, out, err = run([o.accept, "counts", self.v2, "--quick"])
        if code != 0:
            return "released, v2 does not count: " + err.strip()[:160]
        out = [l for l in out.splitlines() if released(l)]
        want = [l for l in self.said.splitlines() if released(l)]
        if out != want:
            differ = [l.split()[0] for l in out if l not in want]
            return "released, differs: " + ", ".join(dict.fromkeys(differ))
        got = run([o.accept, "resolve", self.v2])[:2]
        if self.resolved is None:
            self.resolved = got
        return "" if got == self.resolved else "released, a reply or a timer is lost"


def released(line):
    return re.match(r"(session|entries) ", line) is not None


rows = [l.split("\t") for l in Path(o.lines).read_text().splitlines()]
only = o.only.split(",") if o.only else None
rows = [r for r in rows if not only or r[1] in only]
began = time.monotonic()
seen, reached = {}, collections.defaultdict(set)
with tempfile.TemporaryDirectory(dir=o.scratch) as at:
    for made in o.fixtures.split(","):
        first = Room(Path(at).resolve() / made / "first", made)
        why = first.one()
        assert why == "", f"{made}, with every line in place: {why}"
        here = {int(l) for l in (first.at / "reached").read_text().split()}
        for n in here:
            reached[n].add(made)
        todo = [(r[0] + how, r) for r in rows for how in r[5] if int(r[0]) in here and r[0] + how not in seen]
        rooms = queue.Queue()
        lock = threading.Lock()

        def work(one):
            line, _row = one
            try:
                room = rooms.get_nowait()
            except queue.Empty:
                room = Room(Path(at).resolve() / made / ("room-%d" % threading.get_ident()), made)
                assert room.one() == "", "a second one of the same is not as the first"
            why = room.one(line)
            rooms.put(room)
            return line, why

        with concurrent.futures.ThreadPoolExecutor(o.jobs) as pool:
            for line, why in pool.map(work, todo):
                if why:
                    seen[line] = made + ": " + why
        print(f"{made}: {len(here)} lines run, {len(todo)} ways looked at, {sum(line in seen for line, _r in todo)} seen, {time.monotonic() - began:.0f} s", flush=True)
        shutil.rmtree(Path(at) / made, ignore_errors=True)

table, green, unrun = [], [], []
for r in rows:
    for how in r[5]:
        said = seen.get(r[0] + how) or ("GREEN" if int(r[0]) in reached else "not run")
        table.append("\t".join([r[1], r[2], r[3], how, said, r[6]]))
        if said == "GREEN":
            green.append((r[1], r[3], r[6], how, r[2]))
        elif said == "not run":
            unrun.append((r[1], r[3], r[6], how, r[2]))
if o.table:
    Path(o.table).write_text("\n".join(table) + "\n")
print(f"{len(table)} rows: {len(table) - len(green) - len(unrun)} red, {len(green)} green, {len(unrun)} not run by any made-up v1")
if o.known:
    known = {}
    for l in Path(o.known).read_text().splitlines():
        if l and l[0] != "#":
            what, how, why = l.rsplit(" | ", 2)
            known[what, how] = why
    now = {("%s %s %s" % (a, b, c), how): line for a, b, c, how, line in green + unrun}
    wrong = [f"a blind spot nobody has given a reason for: {k[0]} | {k[1]} (line {line})" for k, line in now.items() if k not in known]
    wrong += [f"no blind spot any more: {k[0]} | {k[1]}" for k in known if k not in now]
    print("\n".join(wrong))
    sys.exit(bool(wrong))
