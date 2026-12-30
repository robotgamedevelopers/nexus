"""nexus's login item, by which launchd opens v2's app and opens it again after a crash: what tools/nexus-switch makes of it.

usage: nexus_login_item_test.py <source root> <scratch directory>
The script's own steps over a made-up launchd, which goes by the login item as it was loaded. No process and no launchctl.
"""
import contextlib
import io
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
        self.job, self.refuses, self.off = None, False, False
        self.app, self.starts = None, 0     # who started the app that runs: "launchd", "open" or nobody

    def call(self, verb, target):
        if verb == "print-disabled":
            return 0, '\t\t"%s" => %s' % (tool["ITEM"], "disabled" if self.off else "enabled")
        if verb == "bootout":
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
    print("ok   look: a login item that is turned off is named")


for case in (opened_again, back, crashed_as_it_ended, go_again, refused, turned_off):
    case()
print("nexus_login_item_test: passed")
