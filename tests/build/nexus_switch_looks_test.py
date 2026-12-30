"""Each look of what tools/nexus-switch keeps and puts back fails once with EIO: the AIs' memories brought into v1, --restore, and what is
put aside. It stops, or it has done all of it; and typed again it does all of it. Nothing is written over, and nothing is lost.

usage: nexus_switch_looks_test.py <source root> <scratch directory>
"""
import contextlib
import errno
import io
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile

ROOT = Path(sys.argv[1])
source = (ROOT / "tools/nexus-switch").read_text()
assert source.rstrip().endswith("sys.exit(main())")
tool = {"__name__": "nexus_switch", "__file__": str(ROOT / "tools/nexus-switch")}
exec(compile(source.rstrip()[:-len("sys.exit(main())")], "nexus-switch", "exec"), tool)
LOOKS = ("stat", "lstat", "listdir", "scandir", "access")


@contextlib.contextmanager
def fails(n):
    """The n-th look fails, once. [how many there were, which one failed]."""
    seen, real = [0, None], {name: getattr(os, name) for name in LOOKS}

    def of(name):
        def look(*a, **k):
            seen[0] += 1
            if seen[0] != n:
                return real[name](*a, **k)
            seen[1] = name + " " + str(a[0] if a else ".")
            if name == "access":
                return False
            raise OSError(errno.EIO, "Input/output error", str(a[0] if a else "."))
        return look
    for name in LOOKS:
        setattr(os, name, of(name))
    try:
        yield seen
    finally:
        for name in LOOKS:
            setattr(os, name, real[name])


def switch(at):
    return tool["Run"](str(at / ".nexus/switch"), {"v1": str(at / "v1"), "home": str(at), "client": str(at / "client"), "to": str(at / "v2"), "bin": str(at / "bin")})


def tree(at):
    return {str(p.relative_to(at)): p.read_text() for p in sorted(at.rglob("*")) if p.is_file()}


def sweep(what, make, act, right):
    """make(at) lays it out, act(run) is done with one look failing, and again with none; right(at, run) is what then has to be so."""
    done = stopped = 0
    for n in range(0, 100000):
        with tempfile.TemporaryDirectory(dir=sys.argv[2]) as at:
            at = Path(at).resolve()
            os.environ["HOME"] = str(at)
            for name in ("v1", "client", "bin"):
                (at / name).mkdir()
            run, text, why = switch(at), io.StringIO(), None
            run.rehearsal = False
            with contextlib.redirect_stdout(text):
                make(at, run)
                run.save()
                with fails(n) as seen:
                    try:
                        act(run)
                    except (tool["Stop"], OSError) as e:
                        why = e
            if n and seen[0] < n:
                break
            where = f"{what}, {seen[1]} failed, {why!r}\n{text.getvalue()}"
            try:
                if why is None and n:
                    right(at, run)
                again = switch(at)
                again.rehearsal = False
                with contextlib.redirect_stdout(text):
                    act(again)
                right(at, again)
            except Exception as e:
                raise AssertionError(where + text.getvalue()) from e
            done, stopped = done + 1, stopped + (why is not None)
    assert done > 5 and stopped > done // 4, (what, done, stopped)
    print(f"ok   {what}: {done - 1} looks, {stopped} of those that failed stopped it", flush=True)


def memories():
    def make(at, run):
        own, place, was = at / "v1/ais/birch/memory", at / "of-v2", at / ".nexus/switch/backup/v1/ais/birch/memory"
        for d in (own, place / "sub", was):
            d.mkdir(parents=True)
        for d, note, both in ((was, "at the switch", "at the switch"), (own, "at the switch", "by v1"), (place, "by v2", "by v2")):
            (d / "note.md").write_text(note)
            (d / "both.md").write_text(both)
        (own / "both.md.from-v2").write_text("somebody's own")
        (place / "sub/new.md").write_text("new")
        run.s.update(back=1, memories={"birch": str(place)})

    def right(at, _run):
        want = {"note.md": "by v2", "both.md": "by v1", "both.md.from-v2": "somebody's own", "both.md.from-v2.2": "by v2", "sub/new.md": "new"}
        assert tree(at / "v1/ais/birch/memory") == want, tree(at / "v1/ais/birch/memory")
        assert tree(at / ".nexus/switch/aside/memories-at-the-switch/birch") == {"note.md": "at the switch"}
    sweep("memories", make, lambda run: run.memories(), right)


def restore():
    good = {"store/snapshot": "whole", "ais/birch/memory/note.md": "at the switch", "harness/codex/one/.codex/auth.json": "login",
            "builds/one/formats": "one"}

    def lay(at, files):
        for name, text in files.items():
            (at / name).parent.mkdir(parents=True, exist_ok=True)
            (at / name).write_text(text)

    def make(at, run):
        lay(at / "v1", good)
        run.backup()
        shutil.copytree(at / "v1/harness", at / ".nexus/switch/backup/v1/harness")
        lay(at / "v1", {"store/snapshot": "damaged", "harness/codex/one/.codex/auth.json": "another", "ais/birch/memory/since.md": "since"})

    def act(run):
        if not run.s.get("tested"):     # a second `back` goes on with a restore that was cut, and does not begin another
            run.restore("v1")
            run.s["tested"] = True
            run.save()

    def right(at, _run):
        assert tree(at / "v1") == good, tree(at / "v1")
        kept = [tree(p) for p in (at / ".nexus/switch/aside").iterdir()]
        assert any(k.get("store/snapshot") == "damaged" and k.get("ais/birch/memory/since.md") == "since" and
                   k.get("harness/codex/one/.codex/auth.json") == "another" for k in kept), kept
    sweep("restore", make, act, right)


def aside():
    def make(at, _run):
        for name, text in (("v2/one", "of v2"), (".nexus/switch/aside/1-v2/one", "of a run before")):
            (at / name).parent.mkdir(parents=True, exist_ok=True)
            (at / name).write_text(text)

    def act(run):
        run.move_noted(run.to, "v2's state", "birch")

    def right(at, run):
        assert tree(at / ".nexus/switch/aside") == {"1-v2/one": "of a run before", "2-v2/one": "of v2"} and not (at / "v2").exists()
        assert run.s["memories"]["birch"] == str(at / ".nexus/switch/aside/2-v2")
    sweep("what is put aside", make, act, right)


def logins():
    def make(at, _run):
        for name in ("one", "two"):
            (at / "v1/harness/codex" / name / ".codex").mkdir(parents=True)
            (at / "v1/harness/codex" / name / ".codex/auth.json").write_text(name)

    def act(run):
        run.s["found"] = run.login_digests()

    def right(_at, run):
        assert sorted(run.s["found"]) == [f"harness/codex/{n}/.codex/auth.json" for n in ("one", "two")] and "shut" not in run.s["found"].values(), run.s["found"]
    sweep("the logins v1 has", make, act, right)


for case in (memories, restore, aside, logins):
    case()
print("nexus_switch_looks_test: passed")
