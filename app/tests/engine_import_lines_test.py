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
import types

p = argparse.ArgumentParser()
for one in ("engine", "lines", "accept", "count", "switch", "scratch"):
    p.add_argument(one)
p.add_argument("--table")
p.add_argument("--known")
p.add_argument("--only")
p.add_argument("--old", action="store_true", help="a comparison from before --released and the logins' own look")
p.add_argument("--jobs", type=int, default=8)
p.add_argument("--fixtures", default="fixture-rich,fixture,fixture-homes,fixture-live")
o = p.parse_args()

switch = types.ModuleType("nexus_switch")   # nexus-switch as it is, but for its last line, which runs it
switch.__file__ = o.switch
source = Path(o.switch).read_text().rstrip()
assert source.endswith("sys.exit(main())")
exec(compile(source[:-len("sys.exit(main())")], o.switch, "exec"), switch.__dict__)
switch.say = lambda *_a: None
LIMIT = 15
RELEASED = [] if o.old else ["--released"]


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
        self.room, self.to, self.rehearsal = room, str(room.v2), False

    def count_v1(self, *how):
        return self.room.count(*how)

    def path(self, name):
        return str(self.room.at / name)


class Room:
    """One made-up v1 and what is imported from it, for one worker."""
    def __init__(self, at, made, *more):
        self.at, self.v1, self.v2, self.made = at, at / "v1", at / "v2", made
        at.mkdir(parents=True)
        code, out, err = run([o.accept, made, self.v1, *(m for m in more if m)])
        assert code == 0, err
        self.what = out.strip()
        self.more = [Path(str(self.v1) + tail) for tail in ("-home", "-client")]
        for d in self.more:
            d.mkdir(exist_ok=True)
        self.said, self.released = self.count(), self.count(*RELEASED)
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
        code, out, err = run([o.accept, "counts", self.v2, "--quick", *RELEASED])
        if code != 0:
            return "released, v2 does not count: " + err.strip()[:160]
        out, want = out.splitlines(), self.released.splitlines()
        if o.old:  # what it looked at then
            out, want = ([l for l in x if l.startswith(("session ", "entries "))] for x in (out, want))
        if out != want:
            return "released, differs: " + ", ".join(dict.fromkeys(l.split()[0] for l in [*(l for l in out if l not in want), *(l for l in want if l not in out)]))
        got = run([o.accept, "resolve", self.v2])[:2]
        if self.resolved is None:
            self.resolved = got
        return "" if got == self.resolved else "released, a reply or a timer is lost"


# Two values of v1's that change places: what v1 had before and v2 has after must differ.
SWAPPED_FILES = {"the logins of two accounts": ("v1/harness/codex/codex-a/.codex/auth.json", "v1/harness/codex/codex-b/.codex/auth.json"),
                 "the Claude sign-ins of two accounts": ("v1/accounts/acct-north/oauth-token", "v1/accounts/acct-south/oauth-token"),
                 "the memories of two AIs": ("v1/ais/alder/memory/MEMORY.md", "v1/ais/birch/memory/MEMORY.md")}
SWAPPED_WORDS = {"what is typed to two AIs": ("v1-client/composers.txt", b"Draft of alder", b"Draft of cedar"),
                 "what waits in two AIs' prompts": ("v1-client/composers.txt", b"Held of alder", b"Held of birch"),
                 "which of two conversations is quiet": ("v1-client/session-quiet.txt", b'" 1\n', b'" 0\n'),
                 "two tabs": ("v1-client/tab-layout.json", b"ai:dale", b"ai:birch"),
                 "when two accounts are back": ("v1/credits", b"999\n", b"988\n"),
                 "two changes to the window": ("v1-client/ui-layer-history.jsonl", b"clock_ink", b"body_size")}


def swaps(at):
    """[(what, whether the comparison says it)]"""
    first = Room(at / "none", "fixture-rich")
    assert first.one() == "", first.one()
    many = int(run([o.accept, "fixture-rich", at / "many"])[1])

    def of(n):
        room = Room(at / ("%d" % n if isinstance(n, int) else "f%d" % [*SWAPPED_FILES, *SWAPPED_WORDS].index(n)), "fixture-rich", str(n) if isinstance(n, int) else None)
        what = room.what
        if not isinstance(n, int):
            what = n
            if n in SWAPPED_FILES:
                a, b = (room.at / f for f in SWAPPED_FILES[n])
                one, other = a.read_bytes(), b.read_bytes()
                a.write_bytes(other), b.write_bytes(one)
            else:
                f, one, other = SWAPPED_WORDS[n]
                f = room.at / f
                text = f.read_bytes()
                assert one in text and other in text, n
                f.write_bytes(text.replace(one, b"\0").replace(other, one).replace(b"\0", other))
        room.said, room.released = room.count(), room.count(*RELEASED)
        itself = room.one()
        if itself:
            return what, "", "with these two exchanged v1 and its import do not agree: " + itself
        # v2 of the exchanged against v1 as it was: what an import that exchanges them would leave.
        room.clear()
        assert run([o.engine, "import", "--from", room.v1, "--to", room.v2, "--home", room.more[0], "--client", room.more[1]])[0] == 0
        lines = set(run([o.accept, "counts", room.v2, "--quick"])[1].splitlines()) ^ set(first.said.splitlines())
        shutil.rmtree(room.at)
        return what, ", ".join(sorted({l.split()[0] for l in lines})), ""

    with concurrent.futures.ThreadPoolExecutor(o.jobs) as pool:
        return list(pool.map(of, [*range(1, many + 1), *SWAPPED_FILES, *SWAPPED_WORDS]))


rows = [l.split("\t") for l in Path(o.lines).read_text().splitlines()]
only = o.only.split(",") if o.only else None
# The lines looked at: those that write the words, kinds, times and order of entries, whose a session is, its title, model and effort,
# goals, prompts, held mail, timers, drafts and logins. Not the import's own accounts of what it did, and not the other kinds of data.
MATTERS = {"importer_sessions.cpp": "transcript_of|read|write|build|v1_cut_mail|v1_waiting_prompts", "importer_session_facts.cpp": "read|put",
           "importer_bus_messages.cpp": ".*", "importer_timers.cpp": ".*", "importer_window.cpp": "read|write|read_tabs|select|read_typed|write_drafts|add",
           "importer_roster.cpp": "read|write", "importer_gate.cpp": "goal_command|held_at_limit|build|commit|session",
           "importer_homes.cpp": "session_account|other_instance|continuing_sessions|first_accounts|plan_vendor_homes", "importer_secrets.cpp": "read_claude",
           "importer_v2_bus.cpp": ".*", "importer_v1_state.cpp": "all_of|read_v1_session_store",
           "v1_parsers.cpp": "get_v1_.*|replay_v1_.*|parse_v1_(notes_text|kept_drafts|composers)", "v1_json.cpp": "parse_v1_(accounts|ais|tab_layout)_json"}
BESIDE = re.compile(r"summed|tally_|notice|notes_|late_|rep_\.|count_|cleared_?\b|tabs;|which |other_tabs_|away_|returned_|afresh|line \+=|primary_|sizes_|settings\(|"
                    r"\.clear\(\)|\.reserve\(|why = |^\+\+(it|at|i)\b|quiet|scale_?|memory|admin|limit = |billing|version|\.board|homeless|elsewhere|there \+=|whole_file|"
                    r"(= [\w:]*\{\}|epoch_ = notes.epoch|sessions_ = .*);")
if not only:
    rows = [r for r in rows if r[1] in MATTERS and re.fullmatch(MATTERS[r[1]], r[3]) and not BESIDE.search(r[6])]
rows = [r for r in rows if not only or r[1] in only]
began = time.monotonic()
seen, reached = {}, collections.defaultdict(set)
blind = []
with tempfile.TemporaryDirectory(dir=o.scratch) as at:
    if "fixture-rich" in o.fixtures and not o.only:
        exchanged = swaps(Path(at).resolve() / "swaps")
        for what, seen_in, wrong_with in exchanged:
            if wrong_with or not seen_in:
                blind.append(f"exchanged and not seen: {what}: {wrong_with}")
        print("\n".join(f"  {what}: {seen_in or 'NOT SEEN ' + why}" for what, seen_in, why in exchanged))
        print(f"{len(exchanged)} pairs exchanged, {len(exchanged) - len(blind)} seen")
    for made in o.fixtures.split(","):
        first = Room(Path(at).resolve() / made / "first", made)
        why = first.one()
        assert why == "", f"{made}, with every line in place: {why}"
        here = {int(l) for l in (first.at / "reached").read_text().split()}
        # A line run once has no neighbour's value to write, and nothing to put before.
        ways = lambda r: [how for how in r[5] if how == "d" or -int(r[0]) in here]
        for r in rows:
            for how in ways(r):
                if int(r[0]) in here:
                    reached[r[0] + how].add(made)
        todo = [(r[0] + how, r) for r in rows for how in ways(r) if int(r[0]) in here and r[0] + how not in seen]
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
        said = seen.get(r[0] + how) or ("GREEN" if r[0] + how in reached else "not run")
        table.append("\t".join([r[1], r[2], r[3], how, said, r[6]]))
        if said == "GREEN":
            green.append((r[1], r[3], r[6], how, r[2]))
        elif said == "not run":
            unrun.append((r[1], r[3], r[6], how, r[2]))
if o.table:
    Path(o.table).write_text("\n".join(table) + "\n")
print(f"{len(table)} rows: {len(table) - len(green) - len(unrun)} red, {len(green)} green, {len(unrun)} not run by any made-up v1, or once only, with nothing to exchange")
if o.known:
    known = {}
    for l in Path(o.known).read_text().splitlines():
        if l and l[0] != "#":
            what, how, why = l.rsplit(" | ", 2)
            known[what, how] = why
    now = {("%s %s %s" % (a, b, c), how): line for a, b, c, how, line in green + [u for u in unrun if u[3] == "d"]}
    wrong = blind + [f"a blind spot nobody has given a reason for: {k[0]} | {k[1]} (line {line})" for k, line in now.items() if k not in known]
    wrong += [f"no blind spot any more: {k[0]} | {k[1]}" for k in known if k not in now]
    print("\n".join(wrong))
    sys.exit(bool(wrong))
