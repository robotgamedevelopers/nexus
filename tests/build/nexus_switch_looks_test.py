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
                again = run     # as another run of the script finds it: by its notes
                again.s = json.loads(Path(run.at).read_text())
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
        before = at / ".nexus/switch/aside/memories-at-the-switch/birch"
        before.mkdir(parents=True)
        (before / "note.md").write_text("at an earlier switch")
        run.s.update(back=1, memories={"birch": str(place)})

    def right(at, _run):
        want = {"note.md": "by v2", "both.md": "by v1", "both.md.from-v2": "somebody's own", "both.md.from-v2.2": "by v2", "sub/new.md": "new"}
        assert tree(at / "v1/ais/birch/memory") == want, tree(at / "v1/ais/birch/memory")
        assert tree(at / ".nexus/switch/aside/memories-at-the-switch/birch") == {"note.md": "at an earlier switch", "note.md.2": "at the switch"}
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


def half_a_copy():
    """cp fails and says nothing, or names only a socket, with a file of the vendors' homes not copied; or a cut left half a directory in
    its place: never taken for done."""
    real = tool["subprocess"].run
    for said, code in (("", 1), ("cp: x is a socket (not copied).\n", 1), ("", 0)):
        for left_there in (False, True):
            with tempfile.TemporaryDirectory(dir=sys.argv[2]) as at:
                at = Path(at).resolve()
                os.environ["HOME"] = str(at)
                files = {"store/snapshot": "whole", "harness/one/login": "login", "harness/one/talk": "talk", "bus-filtered/one": "mail"}
                for name, text in files.items():
                    (at / "v1" / name).parent.mkdir(parents=True, exist_ok=True)
                    (at / "v1" / name).write_text(text)
                (at / "client").mkdir()
                run, text = switch(at), io.StringIO()
                run.rehearsal = False
                with contextlib.redirect_stdout(text):
                    run.backup()
                    for name in tool["LATER"]:
                        shutil.copytree(at / "v1" / name, at / ".nexus/switch/backup/v1" / name)
                    (at / "v1/harness/one/talk").write_text("damaged")

                    def short(cmd, **k):
                        r = real(cmd, **k)
                        if str(cmd[-1]).endswith("harness.new"):
                            os.unlink(cmd[-1] + "/one/talk")
                            r.returncode, r.stderr = code, said
                        return r
                    tool["subprocess"].run = short
                    clone, tool["cloner"] = tool["cloner"], lambda: None
                    try:
                        run.restore("v1")
                        raise AssertionError("half a copy was taken for the whole: " + text.getvalue())
                    except tool["Stop"] as e:
                        assert "harness" in str(e) and "put back" not in text.getvalue(), e
                    finally:
                        tool["subprocess"].run, tool["cloner"] = real, clone
                    if left_there:      # in its place, and no note that it was compared
                        os.rename(at / "v1.restored/harness.new", at / "v1.restored/harness")
                    run.s = json.loads(Path(run.at).read_text())
                    run.restore("v1")
                assert tree(at / "v1") == files, (tree(at / "v1"), text.getvalue())
                assert "its harness and bus-filtered too, byte for byte" in text.getvalue(), text.getvalue()
    print("ok   half a copy of the vendors' homes is never taken for done", flush=True)


@contextlib.contextmanager
def after_go(changed=True):
    """A switch that was made, as `back` finds it: v1 in its backup and written in since, v2 up. What ends and starts either is made up.
    (the directory, open the notes and go `back`, what was done)"""
    with tempfile.TemporaryDirectory(dir=sys.argv[2]) as at:
        at = Path(at).resolve()
        os.environ["HOME"] = str(at)
        for name, text in {"v1/store/snapshot": "whole", "v1/harness/one/login": "login", "v1/builds/one/formats": "one", "client/config": "", "v2/store/log": "of v2"}.items():
            (at / name).parent.mkdir(parents=True, exist_ok=True)
            (at / name).write_text(text)
        did = {"v2 ended": 0, "v1 started": 0, "fails": 0}

        def back(restore):
            run, text = None, io.StringIO()
            with contextlib.redirect_stdout(text):
                try:
                    run = switch(at)
                    run.rehearsal, run.app = False, None

                    def start(*_a):
                        if did["fails"]:
                            did["fails"] -= 1
                            raise tool["Stop"]("cut where v1 is started")
                        did["v1 started"] += 1
                        for k in ("v1_ended", "v1_due"):
                            run.s.pop(k, None)
                        run.save()
                    run.start_v1, run.alone, run.count_v1, run.end_v2 = start, lambda: None, lambda *_a: "", lambda: did.update({"v2 ended": did["v2 ended"] + 1})
                    run.can_go_back, run.v2_processes, run.v2_up = lambda *_a: None, lambda: [], lambda: not did["v2 ended"]
                    run.back(None, None, restore)
                    why = None
                except tool["Stop"] as e:
                    why = str(e)
                finally:
                    for held in ("lock", "shared"):
                        if run or tool["Run"].now:
                            getattr(run or tool["Run"].now, held).close()
            return why, text.getvalue()
        with contextlib.redirect_stdout(io.StringIO()):
            run = switch(at)
            run.rehearsal = False
            run.backup()
            shutil.copytree(at / "v1/harness", at / ".nexus/switch/backup/v1/harness")
            run.s.update(done={"backup": 1, "homes": 1}, v1_ended=True)
            run.save()
            run.lock.close()
            run.shared.close()
        if changed:
            (at / "v1/store/snapshot").write_text("since the switch")
        yield at, back, did


V1 = {"store/snapshot": "whole", "harness/one/login": "login", "builds/one/formats": "one"}


def notes_lost():
    """Each file of the switch's own notes gone, empty or cut short, for back and back --restore: never a false word, nothing is ended or
    moved for a way that cannot be gone to its end, and there is always a way that is said."""
    done = 0
    for name in ("state.json", "both states", "manifest.v1", "stamps.v1", "backup/v1/store/snapshot"):
        for how in ("gone", "empty", "cut"):
            for restore in (False, True):
                for changed in (False, True):
                    with after_go(changed) as (at, back, did):
                        for at_ in [at / ".nexus/switch" / n for n in (("state.json", "state.json.2") if name == "both states" else (name,))]:
                            whole = at_.read_bytes()
                            at_.unlink() if how == "gone" else at_.write_bytes(b"" if how == "empty" else whole[:len(whole) // 2])
                        before = tree(at / "v1")
                        why, text = back(restore)
                        where = f"{name} {how}, restore {restore}, changed {changed}: {why}\n{text}"
                        if why:
                            assert not did["v2 ended"] and not did["v1 started"] and tree(at / "v1") == before and (at / "v2/store/log").exists(), where
                            assert "back" in why, where + "no way is said"
                            if name != "both states":   # the plain way is open still
                                why, text = back(False)
                                assert why is None and did["v1 started"] == 1, where + f"then: {why}\n{text}"
                        else:
                            assert did["v1 started"] == 1 and not (at / "v2").exists(), where
                            assert tree(at / "v1") == (V1 if restore else before), where
                            if changed and not restore:
                                assert "v1 is as it was" not in text and ("NOT all as at the switch" in text or "not known" in text), where
                            if name == "stamps.v1" and not changed:
                                assert "v1 is as it was: 3 entries compared" in text, where
                        done += 1
                        assert not (restore and name.startswith(("manifest", "backup")) and did["v2 ended"] and "v1 is as it was" in text and changed), where
    print(f"ok   the switch's notes gone, empty or cut: {done} ways back", flush=True)


def fails_once():
    """cp leaves a file short and says 1; and is well the next time: the second run ends it."""
    real = tool["subprocess"].run
    with after_go() as (at, back, did):
        clone, tool["cloner"] = tool["cloner"], lambda: None

        def short(cmd, **k):
            r = real(cmd, **k)
            if cmd[0] == "/bin/cp" and "v1.restored" in str(cmd[-1]) and (Path(cmd[-1]) / "snapshot").exists():
                (Path(cmd[-1]) / "snapshot").write_text("wh")
                r.returncode, r.stderr = 1, ""
            return r
        tool["subprocess"].run = short
        try:
            why, text = back(True)
        finally:
            tool["subprocess"].run = real
        assert why and "copied anew" in why and not did["v1 started"], (why, text)
        kept = why.split("what was v1's directory is ")[1].split(". Type")[0]
        assert tree(Path(kept))["store/snapshot"] == "since the switch"
        why, text = back(False)
        tool["cloner"] = clone
        assert why is None and tree(at / "v1") == V1 and did["v1 started"] == 1 and "NOT all" not in text, (why, text)
    print("ok   a cp that fails once: the next run ends the restore", flush=True)


def start_is_owed():
    """Cut where v1 is to be started: any later back starts it."""
    for first, then in ((False, False), (False, True), (True, False), (True, True)):
        for finished_before in (False, True):
            with after_go() as (at, back, did):
                if finished_before:     # and v1 was ended again by hand
                    assert back(False)[0] is None
                    did.update({"v1 started": 0})
                    if not first:       # nothing is owed then
                        continue
                did["fails"] = 1
                why, text = back(first)
                assert why == "cut where v1 is started", (why, text)
                why, text = back(then)
                assert why is None and did["v1 started"] == 1 and "BACK on v1" in text, (first, then, why, text)
    print("ok   a back that was cut where v1 is started is ended by the next, with or without --restore", flush=True)


def whose_login():
    """Two accounts of one provider, each with the login of the other; one in a home of an AI that does not use it; one in a home of
    nobody's; and a roster that cannot be read. None passes for all there."""
    def lay(at, run, places, marks, alike=False):
        (at / "v1/nexus-config").mkdir(parents=True)
        (at / "v1/nexus-config/accounts.json").write_text(json.dumps({"accounts": [{"name": n, "provider": "codex"} for n in ("north", "south")]}))
        (at / "v1/nexus-config/ais.json").write_text(json.dumps({"ais": [{"name": "alder", "accounts": ["north"]}, {"name": "birch", "accounts": ["south"]}]}))
        for n in ("north", "south"):
            put = at / "v1/harness/codex" / n / ".codex/auth.json"
            put.parent.mkdir(parents=True)
            put.write_text("the login of " + n)
        for place, whose in places.items():
            put = at / "v2" / place / ".codex/auth.json"
            put.parent.mkdir(parents=True)
            put.write_text("the login of " + whose)
        (at / "v2/migration/login-seeded").mkdir(parents=True)
        for account, ai in marks.items():
            (at / "v2/migration/login-seeded" / account).write_text(ai + "\n")
    good, marks = {"harness/codex/alder": "north", "harness/codex/birch": "south"}, {"north": "alder", "south": "birch"}
    for what, places, of, says in (
            ("each in its home", good, marks, None),
            ("a further account's home", {"harness/codex/alder": "north", "harness-accounts/codex/birch/south": "south"}, marks, None),
            ("the two exchanged", {"harness/codex/alder": "south", "harness/codex/birch": "north"}, marks, "was meant for"),
            ("the marks exchanged too", {"harness/codex/alder": "south", "harness/codex/birch": "north"}, {"north": "birch", "south": "alder"}, "does not let birch use"),
            ("one not there", {"harness/codex/alder": "north"}, marks, "the login of south is not in the home of birch"),
            ("one more", {**good, "harness/codex/cedar": "north"}, marks, "no account of v1's is marked for: in harness/codex/cedar"),
            ("one in two homes", {**good, "harness-accounts/codex/alder/north": "north"}, marks, "the login of north")):
        with tempfile.TemporaryDirectory(dir=sys.argv[2]) as at:
            at = Path(at).resolve()
            (at / "client").mkdir()
            run, text = switch(at), io.StringIO()
            run.rehearsal = False
            lay(at, run, places, of)
            with contextlib.redirect_stdout(text):
                try:
                    run.logins()
                    assert says is None, what
                except tool["Stop"] as e:
                    assert says and says in str(e), (what, str(e))
                assert "the login of north\n" not in text.getvalue()
                if says is None:
                    whole = (at / "v1/nexus-config/accounts.json").read_text()
                    for broken in ("{", "[]", '{"accounts": 7}', None):
                        path = at / "v1/nexus-config/accounts.json"
                        path.unlink() if broken is None else path.write_text(broken)
                        try:
                            run.logins()
                            raise AssertionError("a roster that does not read was taken for none: " + str(broken))
                        except tool["Stop"] as e:
                            assert "whose each login is is not known" in str(e), e
                        path.write_text(whole)
    print("ok   each login is where it was meant for, or it stops", flush=True)


for case in (memories, restore, aside, logins, half_a_copy, notes_lost, fails_once, start_is_owed, whose_login):
    case()
print("nexus_switch_looks_test: passed")
