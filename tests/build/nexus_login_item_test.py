"""nexus's login item, by which launchd opens v2's app and opens it again after a crash: what tools/nexus-switch makes of it.

usage: nexus_login_item_test.py <source root> <scratch directory> [case]...     (without a name: all but by_others)
The script's own steps over a made-up launchd, which goes by the login item as it was loaded. No process and no launchctl.
"""
import contextlib
import errno
import fcntl
import io
import json
import os
from pathlib import Path
import plistlib
import re
import shlex
import subprocess
import sys
import tempfile
from types import SimpleNamespace

ROOT = Path(sys.argv[1])
source = (ROOT / "tools/nexus-switch").read_text()
assert source.rstrip().endswith("sys.exit(main())")
tool = {"__name__": "nexus_switch", "__file__": str(ROOT / "tools/nexus-switch")}
exec(compile(source.rstrip()[:-len("sys.exit(main())")], "nexus-switch", "exec"), tool)

os.fsync = lambda _fd: None     # no power is cut here, and there are thousands of notes
V1S = b'<?xml version="1.0"?><plist version="1.0"><dict><key>Label</key><string>v1</string></dict></plist>'


class Launchd:
    """As launchd.plist(5) has it: a job runs when it is loaded, and again as KeepAlive says of its last end."""

    def __init__(self):
        self.job, self.refuses, self.off = {"Label": "v1's, whose window has ended"}, False, False
        self.late = False       # it says 5, has the job, and starts it when somebody has looked once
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
        if not Path(at).exists():
            return 2
        self.job = plistlib.loads(Path(at).read_bytes())
        if self.job.get("RunAtLoad") and not self.late:
            self.start()
        return 5 if self.late else 0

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
        def v2_up():
            if there.late and there.job and not there.app:
                there.late = False
                there.start()
                return False
            return there.app is not None
        run.v2_up = v2_up
        run.v2_processes = lambda: ["7"] if there.app else []
        run.v2_gone = lambda: not there.app
        run.end_v2 = lambda: there.ends(0)
        run.take_back_memories = lambda: {}
        run.running = lambda: None      # v1 has ended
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
                assert not {"login_item", "job"} & set(run.s)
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
    assert (item.read_bytes() if item.exists() else None) == v1s and not {"login_item", "job"} & set(run.s)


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
        launchd.late, run.ways["patience"] = True, "2"      # and it has no process yet
        text = said(lambda: run.start(None))
        assert (launchd.app, launchd.starts) == ("launchd", 1) and "did not take" not in text, (launchd.app, text)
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
    for v1s, name in ((V1S, "replace"), (None, "replace")):
        with switch(v1s) as (run, launchd, item):
            said(lambda: run.start(None))
            real = getattr(os, name)

            def refuse(*a, **k):
                if str(item) in map(str, a):
                    raise OSError(errno.EPERM, "Operation not permitted")
                return real(*a, **k)
            setattr(os, name, refuse)
            try:
                stopped(run.back, "is v2's still", "Operation not permitted", "type `back` again")
            finally:
                setattr(os, name, real)
            assert run.settle() == "replaced" and (v1s is None or (Path(run.work) / "login-item.plist").read_bytes() == v1s)
            second_back(run, launchd, item, v1s)
    print("ok   v1's login item cannot be put back: back stops, and finishes the second time")


def copy_damaged():
    """What was saved of v1's login item is cut short, empty, another or gone: it is not put in place, and that is no BACK. A whole one
    put there again, or the word that it goes without, and `back` finishes."""
    for bytes_ in (b"<plist>", b"", V1S + b" ", None):
        for mended in (True, False):
            for late in (False, True):      # damaged before `back` begins, or once it has looked and ended v2
                with switch() as (run, launchd, item):
                    said(lambda: run.start(None))
                    kept, v2s = Path(run.work) / "login-item.plist", run.v2s()

                    def damage():
                        kept.unlink()
                        if bytes_ is not None:
                            kept.write_bytes(bytes_)
                    if late:
                        end = run.end_v2
                        run.end_v2 = lambda: (end(), damage() if kept.exists() and kept.read_bytes() == V1S and launchd.v1 == 0 else None)
                    else:
                        damage()
                    stopped(run.back, "not there any more" if bytes_ is None else "damaged", "`back --accept no-login-item`")
                    assert launchd.v1 == 0 and run.settle() == "replaced" and run.s["done"] and item.read_bytes() == v2s
                    assert late or launchd.app == "launchd", "v2 was ended for it"
                    run.s = json.loads(Path(run.at).read_text())
                    run.end_v2 = lambda: launchd.ends(0)
                    if mended:
                        kept.write_bytes(V1S)
                        second_back(run, launchd, item)
                    else:
                        run.accept = {"no-login-item"}
                        text = said(run.back)
                        assert "BACK on v1" in text and "no-login-item: " in text and "[accepted]" in text, text
                        assert launchd.v1 == 1 and launchd.job is None and not item.exists() and not {"login_item", "job"} & set(run.s)
    with switch() as (run, launchd, item):      # it goes bad as it is copied into its place
        said(lambda: run.start(None))
        real = tool["shutil"].copy2
        tool["shutil"].copy2 = lambda a, b, **k: Path(b).write_bytes(b"<plist>")
        try:
            stopped(run.back, "damaged", "`back --accept no-login-item`")
        finally:
            tool["shutil"].copy2 = real
        second_back(run, launchd, item)
    with switch() as (run, launchd, item):      # accepted, and it is whole: it comes back
        said(lambda: run.start(None))
        run.accept = {"no-login-item"}
        second_back(run, launchd, item)
    print("ok   v1's saved login item is damaged, empty or gone: back stops, and goes on with a whole one or without by name")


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


def stale_number():
    """The lock is held and names a number that is another program's by now: nothing is asked to end."""
    with switch() as (run, launchd, item):
        to = Path(run.to)
        to.mkdir()
        other = subprocess.Popen([sys.executable, "-I", "-c", "import time; time.sleep(60)"])
        real, asked = os.kill, []
        with open(to / "client.sock.lock", "w+") as held:
            fcntl.flock(held, fcntl.LOCK_EX)
            try:
                held.write(f"{os.getpid()}\n")
                held.flush()
                assert tool["writer"](held.name)[0] == str(os.getpid()), "the one that wrote it is not known"
                for part in (f"{os.getpid()}", f"{os.getpid()}\n8\n", ""):
                    held.seek(0)
                    held.truncate()
                    held.write(part)
                    held.flush()
                    assert tool["writer"](held.name) == (None, None), f"a number that is not whole is taken for one: {part!r}"
                was, platform = tool["begun"], sys.platform
                held.write(f"{os.getpid()}\n")
                held.flush()
                os.utime(held.name, (1000.5, 1000.5))
                try:
                    for sys.platform, began, right in (("darwin", 1000, True), ("darwin", 1001, False), ("linux", 1001, True), ("linux", 1002, False)):
                        tool["begun"] = lambda pid: began
                        assert (tool["writer"](held.name)[0] is not None) == right, (sys.platform, began)
                finally:
                    tool["begun"], sys.platform = was, platform
                held.seek(0)
                held.truncate()
                held.write(f"{other.pid}\n")
                held.flush()
                os.utime(held.name, (1e9, 1e9))
                os.kill = lambda pid, what: asked.append(pid)
                stopped(lambda: run.ask_v2(held.name), "does not say as which process", "and run this again")
                assert not asked and "v2_app" not in run.s
            finally:
                os.kill = real
                other.kill()
                other.wait()
    print("ok   a number that is another program's by now: nobody is asked to end")


@contextlib.contextmanager
def going():
    """`go` itself, from its first line, with v1 up: the steps that are not about the app are stand-ins, and each says its name."""
    with switch() as (run, launchd, item):
        at, order = Path(run.installed) / "Contents", []
        at.mkdir(parents=True)
        (at / "Info.plist").write_bytes(plistlib.dumps({"CFBundleShortVersionString": "1.0.80"}))
        run.s = {k: v for k, v in run.s.items() if k == "dirs"} | {"done": {}, "seconds": {}}
        run.save()

        def step(name, does=lambda: None):
            def call(**k):
                order.append("look" if k.get("looking") else name)
                does()
            return call
        for name, method in (("before", "before"), ("backup", "backup"), ("import", "import_"), ("receipt", "receipt"), ("counts", "counts"),
                             ("release", "release"), ("guard", "guard"), ("open", "open_"), ("after", "after"), ("homes", "homes")):
            setattr(run, method, step(name))
        run.still = lambda name: True
        run.running = lambda: None if "end v1" in order else "v1 is running"
        run.exchange = lambda keep, new: order.append("exchange")

        def end_v1():
            order.append("end v1")
            run.s["v1_ended"] = True
            run.save()
        run.end_v1 = end_v1
        yield run, launchd, item, order


def tried_first():
    """What `go` can try with v1 up is tried with v1 up: a fault there leaves v1 running and its app in its place."""
    with going() as (run, launchd, item, order):
        said(lambda: run.go(None))
        assert order == ["look", "end v1", "before", "backup", "import", "receipt", "counts", "release", "guard", "open", "after", "exchange", "homes"], order
        assert launchd.app == "launchd" and item.read_bytes() == run.v2s()
        said(run.back)
        assert launchd.v1 == 1 and item.read_bytes() == V1S and not {"login_item", "job"} & set(run.s)

    def nothing(*_a, **_k):
        raise OSError(errno.EIO, "Input/output error")

    def denied(real, under):
        def call(path, *a, **k):
            if str(path).startswith(under):
                raise OSError(errno.EACCES, "Permission denied")
            return real(path, *a, **k)
        return call
    shut = {"v1's login item cannot be copied": lambda run, launchd, item: (tool["shutil"], "copy2", nothing),
            "the login items cannot be written": lambda run, launchd, item: (os, "mkdir", denied(os.mkdir, str(item.parent) + "/.")),
            "the apps' folder cannot be written": lambda run, launchd, item: (os, "mkdir", denied(os.mkdir, os.path.dirname(run.installed) + "/.")),
            "the logs' folder cannot be written": lambda run, launchd, item: (os, "mkdir", denied(os.mkdir, os.path.dirname(run.work) + "/updates")),
            "a log cannot be written": lambda run, launchd, item: (os, "open", denied(os.open, os.path.dirname(run.work) + "/updates/nexus.log")),
            "v2's state cannot be made": lambda run, launchd, item: (os, "mkdir", denied(os.mkdir, os.path.dirname(run.to) + "/.nexus-switch.")),
            "v1's app says no version": lambda run, launchd, item: (run, "version", lambda app: ""),
            "launchd is silent": lambda run, launchd, item: (run, "launchd", lambda *a: (1, ""))}
    for what, how in shut.items():
        with going() as (run, launchd, item, order):
            where, name, put = how(run, launchd, item)
            real = getattr(where, name)
            setattr(where, name, put)
            try:
                stopped(lambda: run.go(None))
            finally:
                setattr(where, name, real)
            assert order == ["look"], f"{what}: found after {order[-1]}"
            assert item.read_bytes() == V1S and launchd.app is None and "job" not in run.s, what
            order.clear()
            said(lambda: run.go(None))
            assert launchd.app == "launchd" and (Path(run.work) / "login-item.plist").read_bytes() == V1S, what
    print(f"ok   go: {len(shut)} faults that can be found with v1 up are, and v1 runs on")


def changed_meanwhile():
    """v1's login item is changed between its copy and its end: the way back gives the changed one."""
    new = V1S.replace(b"v1", b"v1, changed")
    for when in ("after", "drop"):
        for to in (new, None):
            with going() as (run, launchd, item, order):
                def change():
                    if to is None:
                        if item.exists() and item.read_bytes() == V1S:
                            item.unlink()
                    elif item.exists() and item.read_bytes() == V1S:
                        item.write_bytes(to)
                if when == "after":
                    run.after = change
                else:
                    real = run.drop_item
                    run.drop_item = lambda *a, **k: (real(*a, **k), change())
                said(lambda: run.go(None))
                run.drop_item = tool["Run"].drop_item.__get__(run)
                assert item.read_bytes() == run.v2s()
                run.start_v1 = lambda: None     # it asks for the first one
                said(run.back)
                assert (item.read_bytes() if item.exists() else None) == to, (when, to)
    print("ok   v1's login item changed while the switch works: the changed one is what comes back")


def by_others():
    """Somebody else removes, makes or changes the login item at each step of a `go`, and the process ends at each step from there on; then
    `back`, or `go` again and `back`. And the same in a second `go`, and in `back`: what is done to v2's item is not v1's. What comes back
    is v1's as somebody last left it, never v2's, and launchd has nothing of v2's."""
    new = V1S.replace(b"v1", b"v1, changed")

    def one(v1s, to, part, i, j, how, again):
        """None: there are fewer steps than `i` or `j`. False: a change in the very moment of the rename, which nobody can see."""
        with going() as (run, launchd, item, order):
            if v1s is None:
                item.unlink()
            truth, v2_there, calls, armed = [v1s], [False], [0], [False]
            up = [True]
            run.running = lambda: "v1 is running" if up[0] else None

            def end_v1():
                run.s["v1_ended"] = True
                run.save()      # noted first, as the real one
                up[0] = False

            def start_v1():
                assert launchd.app is None and "KeepAlive" not in (launchd.job or {}), "v1 beside v2's job"
                assert (item.read_bytes() if item.exists() else None) == truth[0], "the login item is not v1's"
                up[0] = True
                run.s.pop("v1_ended", None)
                run.save()
            run.end_v1, run.start_v1 = end_v1, start_v1

            def change():
                if to is None:
                    item.unlink(missing_ok=True)
                else:
                    item.write_bytes(to)
                if not v2_there[0]:
                    truth[0] = to
            unseen = [False]

            def point(real, what):
                def call(*a, **k):
                    lands = what == "replace" and str(item) in map(str, a)
                    is_v2 = lambda: item.exists() and item.read_bytes() == run.v2s()
                    if not armed[0]:
                        r = real(*a, **k)
                        if lands:
                            v2_there[0] = is_v2()
                        return r
                    calls[0] += 1
                    n = calls[0]
                    if n == i:
                        if lands and not v2_there[0]:
                            unseen[0] = True
                            raise Cut
                        change()
                    if n == j and how == "before":
                        raise Cut
                    r = real(*a, **k)
                    if lands:
                        v2_there[0] = is_v2()
                    if n == j:
                        raise Cut
                    return r
                return call
            reals = os.replace, tool["shutil"].copy2
            inner = run.save
            os.replace, tool["shutil"].copy2 = point(reals[0], "replace"), point(reals[1], "copy")
            run.launchd, run.command, run.save = point(run.launchd, "launchd"), point(run.command, "command"), point(inner, "save")
            try:
                if part != "first go":
                    said(lambda: run.go(None))
                if part == "second go":
                    launchd.ends(0)
                armed[0], cut = True, False
                try:
                    said(run.back if part == "back" else lambda: run.go(None))
                except (Cut, tool["Stop"]) as e:
                    cut = isinstance(e, Cut)
                armed[0] = False
                if unseen[0]:
                    return False
                if calls[0] < i or cut is False and calls[0] < j:
                    return None
                run.s = json.loads(Path(run.at).read_text())
                if part == "back":
                    if not up[0]:
                        said(run.back)
                    elif {"login_item", "job"} & set(run.s) or run.s.get("v1_ended"):
                        up[0] = False
                        said(run.back)
                    assert up[0] and (item.read_bytes() if item.exists() else None) == truth[0], "the login item is not v1's"
                elif up[0]:
                    assert (item.read_bytes() if item.exists() else None) == truth[0], "touched with v1 up"
                if part != "back":
                    if again or up[0]:
                        if not launchd.app:
                            said(lambda: run.go(None))
                        assert launchd.app
                    said(run.back)
                assert up[0] and not {"login_item", "job"} & set(run.s)
                v2_there[0] = False
                if again:       # and all of it once more, on what is there now
                    said(lambda: run.go(None))
                    said(run.back)
                    assert up[0]
                return True
            finally:
                os.replace, tool["shutil"].copy2 = reals

    def every(v1s, to, part, again):
        runs = 0
        for i in range(1, 200):
            some = False
            for j in range(i, 200):
                for how in ("before", "after"):
                    try:
                        r = one(v1s, to, part, i, j, how, again)
                    except (AssertionError, KeyError, tool["Stop"]) as e:
                        raise AssertionError(f"v1 {'had one' if v1s else 'had none'}, {'changed' if to else 'removed'} at {i}, cut {how} {j} in the "
                                             f"{part}, then {'go and back' if again else 'back'}: {e!r}") from e
                    if r is None:
                        break
                    some = True
                    runs += r
                if r is None or r is False:
                    break
            if not some:
                assert i > 4, i
                return runs
        raise AssertionError("no end")

    parts = [(v1s, to, part, again) for v1s in (V1S, None) for to in (new, None) for part in ("first go", "second go", "back") for again in (False, True)]
    # Each in a process of its own, for they put their own hands in this one's `os`.
    begun = []
    for of in parts:
        r, w = os.pipe()
        pid = os.fork()
        if pid == 0:
            try:
                os.write(w, str(every(*of)).encode())
                os._exit(0)
            except BaseException as e:
                os.write(w, repr(e).encode()[:3000])
                os._exit(1)
        os.close(w)
        begun.append((pid, r))
    runs, wrong = 0, []
    for pid, r in begun:
        with os.fdopen(r) as f:
            text = f.read()
        if os.waitpid(pid, 0)[1]:
            wrong.append(text)
        else:
            runs += int(text)
    assert not wrong, "\n".join(wrong)
    assert runs > 1000, runs
    print(f"ok   {runs} times somebody else's change, a cut, and the way back: v1's login item is as somebody left it")


def asks(frame):
    """Whether this look at the disk is the script's own."""
    return frame.f_code.co_filename == "nexus-switch"


def every_look():
    """Each look at the disk fails once: that is not taken for `not there`. The step stops, or ends as it should, and again it ends
    as it should."""
    def app(at, version):
        (at / "Contents").mkdir(parents=True)
        (at / "Contents/Info.plist").write_bytes(plistlib.dumps({"CFBundleShortVersionString": version}))

    def version(at):
        return plistlib.loads((Path(at) / "Contents/Info.plist").read_bytes())["CFBundleShortVersionString"]

    def ready(run, launchd, item, step):
        v1, work = Path(run.v1), Path(run.work)
        for name in ("store/log", "accounts/one", "harness/codex/a/x", "push-guard/git-hooks/pre-push"):
            (v1 / name).parent.mkdir(parents=True, exist_ok=True, mode=0o700)
            (v1 / name).write_text(name)
        for d in (v1 / "push-guard", v1 / "push-guard/git-hooks", v1 / "push-guard/git-hooks/pre-push"):
            d.chmod(0o700)
        run.tool = lambda *a, **k: "ok"
        run.ways["codesign"] = "true"
        app(Path(run.installed), "2.0.0" if step.startswith("back") else "1.0.80")
        run.alone, run.exchange = lambda: None, lambda keep, new: None
        if step in ("lift", "guard") or step.startswith("back"):
            Path(run.to).mkdir()
        if step.startswith("back"):
            app(work / "app-v1-1.app", "1.0.80")
            run.s.update(kept=str(work / "app-v1-1.app"), v1_app="1.0.80", installed=run.installed)
            del run.app_back
            said(lambda: run.start(None))
        if step in ("restore", "homes"):
            said(run.backup)
        if step == "restore":
            (v1 / "store/log").write_text("changed")
        if step == "lift":
            run.s["done"]["homes"] = 1
            run.changed, run.moved_memories = lambda: {}, lambda: {}
        run.save()

    def acts(run, step):
        return {"start": lambda: run.start(None), "back": run.back, "back, none": run.back, "back, killed": lambda: run.back("kill -9 7"),
                "backup": run.backup, "restore": lambda: run.restore("v1"), "guard": run.guard, "app": run.app_, "homes": run.homes,
                "lift": run.lift}[step]

    def right(run, launchd, item, step, text):
        v1, work = Path(run.v1), Path(run.work)
        if step == "start":
            return launchd.app == "launchd" and (work / "login-item.plist").read_bytes() == V1S
        if step.startswith("back,") or step == "back":
            return launchd.v1 == 1 and version(run.installed) == "1.0.80" and not Path(run.to).exists() and not {"login_item", "job"} & set(run.s)
        if step == "backup":
            return run.s.get("backup") and all((work / "backup/v1" / n).read_text() == n for n in ("store/log", "accounts/one"))
        if step == "restore":
            return (v1 / "store/log").read_text() == "store/log" and (v1 / "harness/codex/a/x").exists() and not run.s["restoring"]
        if step == "guard":
            return os.path.realpath(Path(run.to) / "push-guard") == str(v1 / "push-guard")
        if step == "app":
            return run.s.get("v1_app") == "1.0.80"
        if step == "homes":
            return (work / "backup/v1/harness/codex/a/x").read_text() == "harness/codex/a/x"
        return "LIFTED" not in text     # the word is there still: nobody took it

    done = 0
    for step in ("start", "back", "back, none", "back, killed", "backup", "restore", "guard", "app", "homes", "lift"):
        for n in range(1, 400):
            with switch(None if step == "back, none" else V1S) as (run, launchd, item):
                ready(run, launchd, item, step)
                calls, armed = [0], [True]

                def looks(real, counts):
                    def look(*a, **k):
                        if armed[0] and counts(a[0], sys._getframe(1)):
                            calls[0] += 1
                            if calls[0] == n:
                                raise OSError(errno.EIO, "Input/output error", str(a[0]))
                        return real(*a, **k)
                    return look
                reals = os.lstat, os.stat, tool["time"].sleep
                os.lstat, os.stat = (looks(r, lambda _p, frame: asks(frame)) for r in reals[:2])
                tool["open"] = looks(open, lambda p, _f: str(p).endswith("Info.plist"))
                tool["time"].sleep = lambda s: None
                text, why = io.StringIO(), None
                try:
                    with contextlib.redirect_stdout(text):
                        try:
                            acts(run, step)()
                        except (tool["Stop"], OSError) as e:
                            why = e
                        armed[0] = False
                        where = f"{step}, look {n}: {why!r}\n"
                        if calls[0] >= n:
                            if why is None:
                                assert right(run, launchd, item, step, text.getvalue()), where + "it went on, and that is not right: " + text.getvalue()
                            else:
                                assert launchd.v1 == 0, where + "v1 was started"
                                run.s = json.loads(Path(run.at).read_text())
                                if step != "start" or not launchd.app:
                                    acts(run, step)()
                                assert right(run, launchd, item, step, text.getvalue()), where + "the second time: " + text.getvalue()
                finally:
                    os.lstat, os.stat, tool["time"].sleep = reals
                    del tool["open"]
                if calls[0] < n:
                    assert why is None and n > 1, (step, why)
                    break
                done += 1
        else:
            raise AssertionError("no end of " + step)
    print(f"ok   {done} looks at the disk, each failing once: none is taken for an answer")


def notes_unseen():
    """Whether there are notes of a switch is not known: they are not begun anew over the old ones."""
    with switch() as (run, launchd, item):
        run.lock.close()
        run.shared.close()
        was, real = Path(run.at).read_bytes(), os.lstat

        def look(path, **k):
            if str(path) == run.at:
                raise OSError(errno.EIO, "Input/output error")
            return real(path, **k)
        os.lstat = look
        try:
            stopped(lambda: tool["Run"](run.work), "could not be looked at")
        finally:
            os.lstat = real
        assert Path(run.at).read_bytes() == was
    print("ok   notes that cannot be looked at are not written over")


def refused():
    with switch() as (run, launchd, item):
        launchd.refuses = True
        text = said(lambda: run.start(None))
        assert launchd.app == "open" and "launchd did not take the login item (exit 5)" in text, text
        said(lambda: run.v2_away(None))
        assert launchd.app is None and item.read_bytes() == V1S
    with switch() as (run, launchd, item):
        real = os.replace

        def refuse(a, b, **k):
            if str(b) == str(item):
                raise OSError(errno.EPERM, "Operation not permitted")
            return real(a, b, **k)
        os.replace = refuse
        try:
            text = said(lambda: run.start(None))
        finally:
            os.replace = real
        assert launchd.app == "open" and launchd.job is None and "the login item was not made v2's" in text, text
        said(run.back)
        assert launchd.v1 == 1 and item.read_bytes() == V1S
    with switch() as (run, launchd, item):      # v1's cannot be kept: nothing is changed or opened
        real, tool["shutil"].copy2 = tool["shutil"].copy2, lambda *a, **k: (_ for _ in ()).throw(OSError(errno.EIO, "Input/output error"))
        try:
            stopped(lambda: run.start(None), "could not be kept", "`back`, which brings v1 up")
        finally:
            tool["shutil"].copy2 = real
        assert launchd.app is None and launchd.job and item.read_bytes() == V1S and "job" not in run.s
        said(lambda: run.start(None))
        assert launchd.app == "launchd"
    print("ok   a login item launchd does not take: v2 is opened all the same, and that is said")


def turned_off():
    with switch() as (run, launchd, _item):
        run.before, run.agents = lambda looking: None, lambda: []
        run.ways.update({w: "echo" for w in ("window-up", "ask-window", "v1-status", "codesign", "quarantine")})
        for launchd.off in (False, True):
            wrong = []
            text = said(lambda: wrong.extend(run.look()))
            assert ("launchd may open v2's app, and again after a crash" in wrong) == launchd.off, text
        # An answer that is none: whatever it says, it is no yes.
        for answer in ((5, "failed"), (1, ""), tool["NotLooked"]("launchctl did not answer in 30 s, and was ended")):
            launchd.off, launchd.faults["print-disabled"], wrong = True, (1, answer), []
            text = said(lambda: wrong.extend(run.look()))
            assert "launchd may open v2's app, and again after a crash" in wrong and "crash: could not ask launchd (" in text, text
        launchd.off, launchd.faults["print"], wrong = False, (1, (112, "Could not find domain")), []
        said(lambda: wrong.extend(run.look()))
        assert "launchd says whether it has nexus's login item" in wrong, wrong
    print("ok   look: a login item that is turned off, and a launchd that does not answer, are named")


for case in (opened_again, back, crashed_as_it_ended, go_again, launchd_keeps_it, launchd_is_silent, taken_after_all, item_stays, copy_damaged, hangs,
             everywhere, tried_first, changed_meanwhile, by_others, every_look, notes_unseen, stale_number, refused, turned_off):
    if case.__name__ in sys.argv[3:] or not sys.argv[3:] and case is not by_others:     # thousands of runs: by name
        case()
print("nexus_login_item_test: passed")
