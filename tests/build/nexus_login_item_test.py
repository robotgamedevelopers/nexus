"""nexus's login item, by which launchd opens v2's app and opens it again after a crash: what tools/nexus-switch makes of it.

usage: nexus_login_item_test.py <source root> <scratch directory> [case]...
The script's own steps over a made-up launchd, which goes by the login item as it was loaded. No process and no launchctl.
"""
import contextlib
import errno
import io
import json
import os
from pathlib import Path
import plistlib
import re
import shlex
import sys
import tempfile
from types import SimpleNamespace

ROOT = Path(sys.argv[1])
source = (ROOT / "tools/nexus-switch").read_text()
assert source.rstrip().endswith("sys.exit(main())")
tool = {"__name__": "nexus_switch", "__file__": str(ROOT / "tools/nexus-switch")}
exec(compile(source.rstrip()[:-len("sys.exit(main())")], "nexus-switch", "exec"), tool)

V1S = b'<?xml version="1.0"?><plist version="1.0"><dict><key>Label</key><string>v1</string></dict></plist>'


class Launchd:
    """As launchd.plist(5) has it: a job runs when it is loaded, and again as KeepAlive says of its last end."""

    def __init__(self):
        self.job, self.refuses, self.off = {"Label": "v1's, whose window has ended"}, False, False
        self.faults, self.hangs, self.leaving = {}, False, False    # faults: what a verb answers instead, so many times
        self.app, self.starts = None, 0     # who started the app that runs: "launchd", "open" or nobody

    def call(self, verb, target, seconds=30):
        times, answer = self.faults.get(verb, (0, None))
        if times:
            self.faults[verb] = times - 1, answer
            if isinstance(answer, Exception):
                raise answer
            return answer
        if verb == "print-disabled":
            return 0, '\t\t"%s" => %s' % (tool["ITEM"], "disabled" if self.off else "enabled")
        if verb == "bootout":
            if self.hangs and self.app == "launchd":
                self.leaving = True     # it is there until its app has ended
                return 36, "Boot-out failed: 36: Operation now in progress"
            there, self.job = self.job, None
            if there and self.app == "launchd":
                self.app = None     # asked to end, and it does
            return 0 if there else 3, ""
        assert verb == "print", verb
        return 0 if self.job else 113, ""

    def bootstrap(self, at):
        if self.refuses or self.job:
            return 5
        self.job = plistlib.loads(Path(at).read_bytes())
        if self.job.get("RunAtLoad"):
            self.start()
        return 0

    def start(self):
        assert self.app is None, "two apps at once"
        self.app, self.starts = "launchd", self.starts + 1

    def ends(self, status):
        by, self.app = self.app, None
        if self.leaving:
            self.job, self.leaving, self.hangs = None, False, False
        again = (self.job or {}).get("KeepAlive")
        if by == "launchd" and (again is True or isinstance(again, dict) and again["SuccessfulExit"] == (status == 0)):
            self.start()


@contextlib.contextmanager
def switch(v1s=V1S):
    with tempfile.TemporaryDirectory(dir=sys.argv[2]) as at:
        at = Path(at).resolve()
        os.environ["HOME"] = str(at)
        for name in ("v1", "client", "bin"):
            (at / name).mkdir()
        item = at / "Library/LaunchAgents" / (tool["ITEM"] + ".plist")
        if v1s is not None:
            item.parent.mkdir(parents=True)
            item.write_bytes(v1s)
        run = tool["Run"](str(at / ".nexus/switch"), {"v1": str(at / "v1"), "home": str(at), "client": str(at / "client"),
                                                      "to": str(at / "v2"), "bin": str(at / "bin")})
        run.app, run.installed = str(at / "new.app"), str(at / "Applications/nexus.app")
        run.ways, run.rehearsal = {"launchctl": "no-launchctl", "patience": "0"}, False
        there = Launchd()

        def command(line, env=None):
            words = shlex.split(line)
            if words[1:2] == ["bootstrap"]:
                return SimpleNamespace(returncode=there.bootstrap(words[3]))
            if words[0] == "/usr/bin/open":
                there.app = there.app or "open"
            elif words[:2] == ["kill", "-9"]:
                there.ends(-9)
            return SimpleNamespace(returncode=0)
        run.launchd, run.command = there.call, command
        run.v2_up = lambda: there.app is not None
        run.v2_processes = lambda: ["7"] if there.app else []
        run.v2_gone = lambda: not there.app
        run.end_v2 = lambda: there.ends(0)
        run.take_back_memories = lambda: {}
        run.look_at_v1, run.app_back, run.alone = lambda restore: [], lambda: None, lambda: None
        run.v1_program = lambda: __file__     # it is where it was
        there.v1 = 0

        def start_v1():
            # v1's own, never touched, opens nothing before the next login.
            assert there.app is None and "KeepAlive" not in (there.job or {}), "v1 is started beside what launchd may open"
            assert (item.read_bytes() if item.exists() else None) == v1s, "v1 is started with v2's login item"
            there.v1 += 1
        run.start_v1 = start_v1
        run.s.update(v1_ended=True, done={"start": 1})
        run.save()
        yield run, there, item


def said(what):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        what()
    return out.getvalue()


def opened_again():
    with switch() as (run, launchd, item):
        text = said(lambda: run.start(None))
        assert (launchd.app, launchd.starts) == ("launchd", 1) and "updates/nexus.log" in text, text
        for status in (-9, -11, 1, -6):
            launchd.ends(status)
            assert launchd.app == "launchd", f"an app that ended with {status} is not opened again"
        launchd.ends(0)
        assert launchd.app is None, "an app that was quit is opened again"
        job = plistlib.loads(item.read_bytes())
        assert job == launchd.job and job["ThrottleInterval"] >= 10, "a crash loop has no brake"
        assert job["ProgramArguments"] == [run.installed + "/Contents/MacOS/Nexus"], job
        end = re.search(r"kServiceEndSeconds = (\d+)", (ROOT / "core/boot/ordered_stop.h").read_text())[1]
        assert job["ExitTimeOut"] >= int(end), "launchd kills an app that saves a login"
        assert Path(job["StandardErrorPath"]).stat().st_mode & 0o077 == 0, "its log is everybody's to read"
        name = re.search(r'kLoginItem\[\] = "(.*)"', (ROOT / "app/engine/login_item.h").read_text())[1]
        assert job["Label"] == name == item.stem == plistlib.loads((ROOT / "macos" / (name + ".plist")).read_bytes())["Label"]
        assert [f.name for f in item.parent.iterdir()] == [item.name], "two login items open nexus"
    print("ok   launchd opens the app, and again after a crash or a kill, but not after a quit")


def back():
    for v1s in (V1S, None):
        for stop in (None, "kill -9 7"):
            with switch(v1s) as (run, launchd, item):
                said(lambda: run.start(None))
                said(lambda: run.v2_away(stop))
                assert launchd.app is None and launchd.job is None, f"launchd opened v2 again beside v1 ({stop})"
                assert (item.read_bytes() if item.exists() else None) == v1s, "v1's login item is not as it was"
                assert "item" not in run.s
    print("ok   back: launchd lets go of v2, killed or not, and the login item is v1's again, or none")


def crashed_as_it_ended():
    with switch() as (run, launchd, item):
        said(lambda: run.start(None))
        run.end_v2 = lambda: launchd.ends(-11)
        said(lambda: run.v2_away(None))
        assert launchd.app is None and launchd.job is None and item.read_bytes() == V1S
    print("ok   back with a v2 that crashes as it ends: the one launchd opened is ended too")


def go_again():
    with switch() as (run, launchd, item):
        said(lambda: run.start(None))
        launchd.ends(0)
        said(lambda: run.start(None))      # v2 had ended: `go` starts it again
        assert launchd.app == "launchd" and launchd.starts == 2
        said(lambda: run.v2_away(None))
        assert item.read_bytes() == V1S, "v2's login item was kept as v1's"
    print("ok   go a second time: one app, and v1's own login item is still what is kept")


def stopped(what, *words):
    try:
        text = said(what)
    except tool["Stop"] as e:
        assert all(w in str(e) for w in words), e
        return
    raise AssertionError("it went on:\n" + text)


def second_back(run, launchd, item, v1s=V1S):
    assert launchd.v1 == 0 and run.s["done"], "nothing is left to go back from"
    text = said(run.back)
    assert "BACK on v1" in text and launchd.v1 == 1 and launchd.job is None, text
    assert (item.read_bytes() if item.exists() else None) == v1s and "item" not in run.s


def launchd_keeps_it():
    """bootout is refused, and launchd has the job still: v1 is not started beside it."""
    for stop in (None, "kill -9 7"):
        with switch() as (run, launchd, item):
            said(lambda: run.start(None))
            launchd.faults["bootout"] = 99, (5, "Boot-out failed: 5: Input/output error")
            stopped(lambda: run.back(stop), "has nexus's login item still", "`launchctl bootout gui/", "the same again")
            launchd.faults.clear()
            second_back(run, launchd, item)
    with switch() as (run, launchd, item):      # and in `go`, where it is v1's: no way past it by `open`
        launchd.faults["bootout"] = 99, (5, "")
        stopped(lambda: run.start(None), "has nexus's login item still", "`launchctl bootout gui/")
        assert launchd.app is None and item.read_bytes() == V1S
        launchd.faults.clear()
        said(lambda: run.start(None))
        assert launchd.app == "launchd"
    print("ok   launchd keeps the login item: go and back stop, name the command, and finish the second time")


def launchd_is_silent():
    """The question fails, which is not that launchd does not have it."""
    for answer in ((112, "Could not find domain"), (1, ""), tool["NotLooked"]("launchctl did not answer in 30 s, and was ended"), OSError(5, "x")):
        with switch() as (run, launchd, item):
            said(lambda: run.start(None))
            launchd.faults["print"] = 1, answer
            stopped(run.back, "Nothing was changed, and v2 is as it was")   # asked before v2 is ended
            assert launchd.app == "launchd"
            launchd.faults["print"] = 99, answer
            stopped(lambda: run.v2_away(None), "does not say whether it has nexus's login item", "`launchctl bootout gui/")
            launchd.faults.clear()
            second_back(run, launchd, item)
        with switch() as (run, launchd, item):
            launchd.faults["print"] = 99, answer
            stopped(run.launchd_answers, "launchctl print gui/")
            stopped(lambda: run.start(None), "does not say whether")
            assert launchd.app is None
            launchd.faults.clear()
            said(lambda: run.start(None))
            assert launchd.app == "launchd"
    print("ok   launchd does not say what it has: v2 stays up where it is, nothing is opened, and the second time finishes")


def taken_after_all():
    """bootstrap says 5, and launchd has it; or then says nothing: neither is a reason to open it by hand."""
    with switch() as (run, launchd, item):
        inner = run.command

        def command(line, env=None):
            r = inner(line, env)
            if " bootstrap " in line:
                r.returncode = 5
            return r
        run.command = command
        text = said(lambda: run.start(None))
        assert launchd.app == "launchd" and "did not take" not in text, text
    with switch() as (run, launchd, item):
        launchd.refuses = True
        launchd.call, call = (lambda verb, target, seconds=30: (1, "") if verb == "print" and item.read_bytes() != V1S
                              else call(verb, target, seconds)), launchd.call
        run.launchd = lambda *a: launchd.call(*a)
        stopped(lambda: run.start(None), "does not say whether", "v2 is not opened beside")
        assert launchd.app is None
        launchd.call, launchd.refuses = call, False
        said(lambda: run.start(None))
        assert launchd.app == "launchd"
    print("ok   a bootstrap that fails is looked into before v2 is opened without launchd")


def item_stays():
    """v1's login item cannot be put back: v1 is not started on v2's, and the second time puts it back."""
    for v1s, name in ((V1S, "replace"), (None, "unlink")):
        with switch(v1s) as (run, launchd, item):
            said(lambda: run.start(None))
            real = getattr(os, name)

            def refuse(*a, **k):
                if str(a[-1]) == str(item):
                    raise OSError(errno.EPERM, "Operation not permitted")
                return real(*a, **k)
            setattr(os, name, refuse)
            try:
                stopped(run.back, "is v2's still", "Operation not permitted", "type `back` again")
            finally:
                setattr(os, name, real)
            assert "item" in run.s and (v1s is None or (Path(run.work) / "login-item.plist").read_bytes() == v1s)
            second_back(run, launchd, item, v1s)
    with switch() as (run, launchd, item):      # v1's is gone from WORK: v2's goes all the same, and that is said
        said(lambda: run.start(None))
        (Path(run.work) / "login-item.plist").unlink()
        text = said(lambda: run.v2_away(None))
        assert "v1's login item is not in" in text and not item.exists(), text
    print("ok   v1's login item cannot be put back: back stops, and finishes the second time")


def hangs():
    """A v2 that hangs is in launchd until it is killed: that is not waited for before the kill, but after it."""
    with switch() as (run, launchd, item):
        said(lambda: run.start(None))
        launchd.hangs = True
        run.end_v2 = lambda: (_ for _ in ()).throw(tool["Stop"]("v2 did not end"))
        stopped(run.back, "v2 did not end")
        assert launchd.app == "launchd" and launchd.job, "launchd let go of a v2 that runs on"
        text = said(lambda: run.back("kill -9 7"))
        assert "BACK on v1" in text and launchd.v1 == 1, text
    print("ok   back with a v2 that hangs, and its kill")


class Cut(BaseException):
    """The process ends here."""


def everywhere():
    """Each call that touches launchd, a file of the login item or the notes fails, or is the last thing this process does: then a second
    run finishes, and never are two apps opened, nor v1 beside v2's login item."""
    done = 0
    for part in ("start", "back", "kill"):
        for how in ("fails", "ends before", "ends after"):
            for n in range(1, 60):
                with switch() as (run, launchd, item):
                    if part != "start":
                        said(lambda: run.start(None))
                    calls, armed = [0], [True]

                    def point(real, fail):
                        def call(*a, **k):
                            if not armed[0]:
                                return real(*a, **k)
                            calls[0] += 1
                            hit = calls[0] == n
                            if hit and how == "ends before":
                                raise Cut
                            if hit and how == "fails":
                                return fail(a)
                            r = real(*a, **k)
                            if hit:
                                raise Cut
                            return r
                        return call

                    def refuse(_a):
                        raise OSError(errno.EIO, "Input/output error")
                    real_replace, real_copy = os.replace, tool["shutil"].copy2
                    run.launchd = point(launchd.call, lambda a: (5, "Input/output error"))
                    run.command = point(run.command, lambda a: SimpleNamespace(returncode=5))
                    os.replace, tool["shutil"].copy2 = point(real_replace, refuse), point(real_copy, refuse)
                    text, why = io.StringIO(), None
                    try:
                        with contextlib.redirect_stdout(text):
                            {"start": lambda: run.start(None), "back": run.back, "kill": lambda: run.back("kill -9 7")}[part]()
                    except (tool["Stop"], OSError, Cut) as e:
                        why = e
                    finally:
                        armed[0] = False
                        os.replace, tool["shutil"].copy2 = real_replace, real_copy
                    if calls[0] < n:
                        break
                    done += 1
                    where = f"{part}, call {n} {how}: {why!r}\n{text.getvalue()}"
                    assert launchd.v1 == 0 or part != "start", where
                    if why is None:
                        assert launchd.app if part == "start" else launchd.v1 == 1, "it ended well, and nothing runs: " + where
                    else:
                        run.s = json.loads(Path(run.at).read_text())    # as another run finds it
                    if part == "start" and not launchd.app:
                        with contextlib.redirect_stdout(io.StringIO()):
                            run.drop_item()
                            run.start(None)
                    if part == "start":
                        assert launchd.app, where
                        run.s["done"] = {"start": 1}
                    if launchd.v1 == 0:
                        try:
                            with contextlib.redirect_stdout(text):
                                run.back("kill -9 7" if part == "kill" else None)
                        except Exception as e:
                            raise AssertionError(f"the second run: {e!r}, app {launchd.app}, job {launchd.job}, after {where}") from e
                    assert launchd.v1 == 1 and "KeepAlive" not in (launchd.job or {}) and item.read_bytes() == V1S, where
            else:
                raise AssertionError("no end of " + part)
    assert done >= 50, done
    print(f"ok   {done} faults and cuts, one at each call: a second run finishes each")


def refused():
    with switch() as (run, launchd, item):
        launchd.refuses = True
        text = said(lambda: run.start(None))
        assert launchd.app == "open" and "launchd did not take the login item (exit 5)" in text, text
        said(lambda: run.v2_away(None))
        assert launchd.app is None and item.read_bytes() == V1S
    with switch() as (run, launchd, item):
        item.unlink()
        item.parent.rmdir()
        item.parent.write_text("no directory")
        text = said(lambda: run.start(None))
        assert launchd.app == "open" and "the login item was not made v2's" in text, text
    print("ok   a login item launchd does not take: v2 is opened all the same, and that is said")


def turned_off():
    with switch() as (run, launchd, _item):
        run.before, run.agents = lambda looking: None, lambda: []
        run.ways.update({w: "echo" for w in ("window-up", "ask-window", "v1-status", "codesign", "quarantine")})
        for launchd.off in (False, True):
            wrong = []
            text = said(lambda: wrong.extend(run.look()))
            assert ("launchd may open v2's app, and again after a crash" in wrong) == launchd.off, text
        launchd.off, launchd.faults["print"], wrong = False, (1, (112, "Could not find domain")), []
        said(lambda: wrong.extend(run.look()))
        assert "launchd says whether it has nexus's login item" in wrong, wrong
    print("ok   look: a login item that is turned off, and a launchd that does not answer, are named")


for case in (opened_again, back, crashed_as_it_ended, go_again, launchd_keeps_it, launchd_is_silent, taken_after_all, item_stays, hangs,
             everywhere, refused, turned_off):
    if not sys.argv[3:] or case.__name__ in sys.argv[3:]:
        case()
print("nexus_login_item_test: passed")
