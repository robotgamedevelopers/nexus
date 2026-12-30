"""tools/nexus-update once nexus was asked to end: whatever fails then, nexus is opened again and the way back is kept.

usage: nexus_update_faults_test.py <source root>
The tool's own order of steps, with stand-ins for nexus, the copy and the exchange: no process, no time and no app.
"""
import errno
import fcntl
import importlib.machinery
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace

sys.dont_write_bytecode = True
loader = importlib.machinery.SourceFileLoader("nexus_update", str(Path(sys.argv[1]) / "tools/nexus-update"))
tool = importlib.util.module_from_spec(importlib.util.spec_from_loader("nexus_update", loader))
loader.exec_module(tool)

tempfile.gettempdir()    # it writes as it looks for one, which is no word of the tool's
real_holder = tool.holder
write, sleep, monotonic, kill = os.write, tool.time.sleep, tool.time.monotonic, os.kill


class Case:
    """An installed app "old", a "new" one, and a nexus that runs what is installed. `bad`: the app that does not come up."""

    def __init__(self, at, bad=None):
        self.at, self.bad, self.runs, self.words = Path(at), bad, "old", []
        self.installed, self.new, self.dir = self.at / "nexus.app", self.at / "new.app", self.at / "kept"
        for app, name in ((self.installed, "old"), (self.new, "new")):
            app.mkdir()
            (app / "name").write_text(name)
        self.dir.mkdir()
        self.update = tool.Update(SimpleNamespace(installed=self.installed, state=self.at / "state", dir=self.dir, open_with=None))
        self.update.tool = SimpleNamespace(content_hash=self.name, lay=self.lay, exchange=self.exchange)
        self.update.running = lambda: 7 if self.runs else 0
        self.update.end = self.end
        self.update.open_and_watch = self.open

    @staticmethod
    def name(app):
        return (app / "name").read_text()

    def lay(self, source, place):
        place.mkdir()
        (place / "name").write_text(self.name(source))

    def exchange(self, one, other):
        between = self.at / "between"
        one.rename(between)
        other.rename(one)
        between.rename(other)

    def end(self, pid):
        self.runs = None
        tool.say("nexus has ended")

    def open(self):
        name = self.name(self.installed)
        self.runs = None if name == self.bad else name
        return "" if self.runs else "it did not start"

    def run(self, fails=lambda n: False):
        said = 0

        def log(fd, words):
            nonlocal said
            said += 1
            if fails(said):
                raise OSError(errno.ENOSPC, "No space left on device")
            self.words.append(words.decode())
            return len(words)
        os.write = log
        try:
            self.code = self.update.run(self.new, True)
        finally:
            os.write = write
        return said

    def kept(self):
        return [self.name(app) for app in self.dir.glob("nexus-*.app")]


def with_case(check, **words):
    with tempfile.TemporaryDirectory() as at:
        return check(Case(at, **words))


def updated(case, fails=lambda n: False):
    said = case.run(fails)
    assert (case.code, case.runs, case.name(case.installed), case.kept()) == (0, "new", "new", ["old"]), vars(case)
    record = json.loads(case.update.record.read_text())
    assert case.name(Path(record["app"])) == record["build"] == "old", record
    return said


def went_back(case, fails=lambda n: False):
    said = case.run(fails)
    assert (case.code, case.runs, case.name(case.installed), case.kept()) == (1, "old", "old", []), vars(case)
    assert not case.update.record.exists(), "a build that never was up is the way back"
    return said


def log_that_fails():
    """One line that cannot be written, each in its turn, and a disk that stays full from each line on."""
    for check, bad in ((updated, None), (went_back, "new")):
        lines = with_case(check, bad=bad)
        assert lines >= 4, lines
        for n in range(1, lines + 1):
            with_case(lambda case: check(case, lambda at: at == n), bad=bad)
            with_case(lambda case: check(case, lambda at: at >= n), bad=bad)
    print("ok   an update, and one that goes back, whichever lines of the log cannot be written")


def exchange_that_fails():
    def check(case):
        def refused(one, other):
            raise OSError(errno.EPERM, "refused")
        case.update.tool.exchange = refused
        went_back(case, lambda at: True)
    with_case(check)
    print("ok   the apps do not change places and the log cannot be written: nexus is opened again as it was")


def look_that_fails():
    """The look whether nexus has ended fails once: it was asked to, so its end is waited for all the same."""
    looks, asked = [], []

    def any_there(pids):
        looks.append(pids)
        if len(looks) == 1:
            raise OSError(errno.EAGAIN, "Resource temporarily unavailable")
        return len(looks) < 4
    tool.children, tool.any_there, tool.holder = lambda pid: {"--app-server": 8}, any_there, lambda state: 0 if asked else 7
    tool.time.sleep, tool.time.monotonic, os.kill = lambda s: None, lambda: 0, lambda pid, signal: asked.append(pid)
    try:
        def check(case):
            del case.update.end
            case.update.end(7)
        with_case(check)
    finally:
        tool.time.sleep, tool.time.monotonic, os.kill = sleep, monotonic, kill
    assert asked == [7] and looks == [[7, 8]] * 4, (asked, looks)
    print("ok   a look that fails while nexus ends: it is waited for, and asked once")


def watch_that_fails():
    """The new app cannot be watched: the one before is put back and opened."""
    def check(case):
        opened = case.open

        def watched():
            if case.name(case.installed) == "new":
                case.runs = "new"
                raise OSError(errno.EAGAIN, "Resource temporarily unavailable")
            return opened()
        case.update.open_and_watch = watched
        went_back(case)
        assert "WENT BACK" in case.words[-1], case.words
    with_case(check)
    print("ok   an error while the new app is watched: the one before is there again")


def hangs():
    """A nexus that does not end: the log says which processes, and what to do. It is waited for."""
    clock, looks = [0], []
    tool.children, tool.holder = lambda pid: {"--app-server": 8}, lambda state: 0
    tool.any_there = lambda pids: looks.append(pids) or len(looks) < 1500
    tool.time.sleep, tool.time.monotonic, os.kill = lambda s: clock.__setitem__(0, clock[0] + s), lambda: clock[0], lambda pid, signal: None
    said, os.write = [], lambda fd, words: said.append(words.decode()) or len(words)
    try:
        def check(case):
            del case.update.end
            case.update.end(7)
        with_case(check)
    finally:
        os.write, tool.time.sleep, tool.time.monotonic, os.kill = write, sleep, monotonic, kill
    assert len(said) == 3 and "processes 7 8) has not ended after 120 s" in said[1] and "SWITCH-STEPS.md, F1" in said[1], said
    print("ok   a nexus that hangs as it ends: named, with the page that says what to do")


def opened_again():
    """A nexus that is killed because it hangs, or crashes as it ends, is opened again by launchd: that one is asked to end too, and
    the apps change places once it has."""
    runs, asked, looks = [7], [], [0]

    def looked(state):
        looks[0] += 1
        assert looks[0] < 1000, "it waits for a nexus nobody asked to end"
        if looks[0] == 5:
            runs[0] = 9
        return runs[0]

    def ask(pid, signal):
        asked.append(pid)
        if pid == 9:
            runs[0] = 0
    failed = []

    def children(pid):
        if pid == 9 and not failed:
            failed.append(pid)
            raise OSError(errno.EAGAIN, "Resource temporarily unavailable")
        return {"--app-server": pid + 1}
    tool.children, tool.any_there, tool.holder = children, lambda pids: bool(runs[0]), looked
    tool.time.sleep, tool.time.monotonic, os.kill = lambda s: None, lambda: 0, ask
    said, os.write = [], lambda fd, words: said.append(words.decode()) or len(words)
    try:
        def check(case):
            del case.update.end
            case.update.end(7)
        with_case(check)
    finally:
        os.write, tool.time.sleep, tool.time.monotonic, os.kill = write, sleep, monotonic, kill
    assert failed and asked == [7, 9] and "opened again meanwhile (process 9)" in said[0], (asked, said)
    print("ok   a nexus that launchd opens again while the update waits for its end: asked to end too")


def stale_number():
    """The lock is held and names a number that is another program's by now: nothing is asked to end, and nexus stays as it is."""
    with tempfile.TemporaryDirectory() as at:
        state, asked = Path(at), []
        lock = state / "client.sock.lock"
        other = subprocess.Popen([sys.executable, "-I", "-c", "import time; time.sleep(60)"])
        with open(lock, "w+") as held:
            fcntl.flock(held, fcntl.LOCK_EX)
            try:
                held.write(f"{os.getpid()}\n")
                held.flush()
                assert real_holder(state) == os.getpid(), "the one that wrote it is not known"
                for part in (f"{os.getpid()}", f"{os.getpid()}\n8\n", f"{os.getpid()} \n"):
                    held.seek(0)
                    held.truncate()
                    held.write(part)
                    held.flush()
                    assert real_holder(state) == -1, f"a number that is not whole is taken for one: {part!r}"
                was, platform = tool.begun, tool.sys.platform
                held.seek(0)
                held.truncate()
                held.write(f"{os.getpid()}\n")
                held.flush()
                os.utime(lock, (1000.5, 1000.5))
                try:
                    for tool.sys.platform, began, right in (("darwin", 1000, True), ("darwin", 1001, False), ("linux", 1001, True), ("linux", 1002, False)):
                        tool.begun = lambda pid: began
                        assert (real_holder(state) > 0) == right, (tool.sys.platform, began)
                finally:
                    tool.begun, tool.sys.platform = was, platform
                held.seek(0)
                held.truncate()
                held.write(f"{other.pid}\n")
                held.flush()
                os.utime(lock, (1e9, 1e9))
                assert real_holder(state) == -1, "another program is taken for nexus"
                tool.holder, tool.children, os.kill = real_holder, lambda pid: {}, lambda pid, signal: asked.append(pid)

                def check(case):
                    del case.update.end
                    case.update.state = state
                    assert case.update.opened_again([7]) == []
                    try:
                        case.update.end(other.pid)
                    except tool.Stop as e:
                        assert "is not known to be now" in str(e), e
                        return
                    raise AssertionError("it went on")
                with_case(check)
                assert not asked, asked
            finally:
                os.kill = kill
                other.kill()
                other.wait()
    print("ok   a number that is another program's by now: nobody is asked to end")


def one_at_a_time():
    with tempfile.TemporaryDirectory() as at:
        first = tool.only_one(Path(at) / "updates", "nexus-switch")
        try:
            tool.only_one(Path(at) / "updates", "nexus-update")
            raise AssertionError("both have the lock")
        except tool.Stop as e:
            assert f"nexus-switch (process {os.getpid()}) works" in str(e), e
        first.close()
        tool.only_one(Path(at) / "updates", "nexus-update").close()
    print("ok   nexus-switch and nexus-update: one at a time")


hangs()
opened_again()
stale_number()
one_at_a_time()
log_that_fails()
exchange_that_fails()
watch_that_fails()
look_that_fails()
print("nexus_update_faults_test: passed")
