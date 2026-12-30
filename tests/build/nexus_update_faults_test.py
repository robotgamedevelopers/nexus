"""tools/nexus-update once nexus was asked to end: whatever fails then, nexus is opened again and the way back is kept.

usage: nexus_update_faults_test.py <source root>
The tool's own order of steps, with stand-ins for nexus, the copy and the exchange: no process, no time and no app.
"""
import errno
import importlib.machinery
import importlib.util
import json
import os
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace

sys.dont_write_bytecode = True
loader = importlib.machinery.SourceFileLoader("nexus_update", str(Path(sys.argv[1]) / "tools/nexus-update"))
tool = importlib.util.module_from_spec(importlib.util.spec_from_loader("nexus_update", loader))
loader.exec_module(tool)

tempfile.gettempdir()    # it writes as it looks for one, which is no word of the tool's
write, sleep, monotonic, kill = os.write, tool.time.sleep, tool.time.monotonic, os.kill
orig_children, orig_any_there, orig_holder = tool.children, tool.any_there, tool.holder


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
    tool.children, tool.any_there, tool.holder = lambda pid: {"--app-server": 8}, any_there, lambda state: 0
    tool.time.sleep, tool.time.monotonic, os.kill = lambda s: None, lambda: 0, lambda pid, signal: asked.append(pid)
    try:
        def check(case):
            del case.update.end
            case.update.end(7)
        with_case(check)
    finally:
        tool.time.sleep, tool.time.monotonic, os.kill = sleep, monotonic, kill
        tool.children, tool.any_there, tool.holder = orig_children, orig_any_there, orig_holder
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
        tool.children, tool.any_there, tool.holder = orig_children, orig_any_there, orig_holder
    assert len(said) == 3 and "processes 7 8) has not ended after 120 s" in said[1] and "SWITCH-STEPS.md, F1" in said[1], said
    print("ok   a nexus that hangs as it ends: named, with the page that says what to do")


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




import fcntl
import pwd
import shlex
import shutil
import signal
import subprocess
import time as real_time

TOOL_PATH = Path(sys.argv[1]).resolve() / "tools/nexus-update"


def assert_true_start_command(last_line: str):
    """Golden Rule: when no nexus runs, the last line must be one true runnable command that starts one."""
    line = last_line.strip()
    assert line and not line.startswith("NOT UPDATED:") and not line.startswith("STOPPED"), f"not a command: {line!r}"
    tokens = shlex.split(line)
    assert tokens, f"empty command: {line!r}"
    allowed = ("/usr/bin/open", "kill", "/usr/sbin/lsof", "lsof", "/usr/bin/xattr", "rm", "mv", sys.executable)
    assert tokens[0] in allowed or tokens[0].endswith("/nexus-server"), f"unexpected command head {tokens[0]!r} in {line!r}"


class SignedStandIn:
    """Stand-in for nexus-update-client with certificate vs ad-hoc signers, major version, verification, and quarantine."""

    def __init__(self, at: Path):
        self.at = at

    @staticmethod
    def write_app(app: Path, build: str, major_ver: str = "2", signer: str = "cert-A",
                  quarantined: bool = False, whole: bool = True):
        app.mkdir(parents=True, exist_ok=True)
        (app / "meta.json").write_text(json.dumps({
            "build": build,
            "major": major_ver,
            "signer": signer,
            "quarantined": quarantined,
            "whole": whole,
        }))
        return app

    @staticmethod
    def _meta(app: Path) -> dict:
        return json.loads((Path(app) / "meta.json").read_text())

    def verify(self, app: Path):
        m = self._meta(app)
        if not m.get("whole", True):
            raise subprocess.CalledProcessError(1, ["/usr/bin/codesign", "--verify", str(app)], stderr=f"{app}: invalid signature")

    def major(self, app: Path) -> str:
        return str(self._meta(app).get("major", "2"))

    def content_hash(self, app: Path) -> str:
        self.verify(app)
        return f"CDHash={self._meta(app)['build']}"

    def signer_info(self, app: Path):
        s = self._meta(app).get("signer", "adhoc")
        if s == "adhoc":
            return True, ""
        return False, f'identifier "com.robotgamedevelopers.nexus" and certificate root = H"{s}"'

    def same_signer(self, installed: Path, staged: Path, allow_resign: bool = False):
        ia, ir = self.signer_info(installed)
        sa, sr = self.signer_info(staged)
        if not ia and not allow_resign and ir != sr:
            raise subprocess.CalledProcessError(1, ["/usr/bin/codesign", "-R"], stderr="signer mismatch")
        return ia, ir, sa, sr

    def same_signer_both_ways(self, installed: Path, staged: Path):
        try:
            res = self.same_signer(installed, staged)
            self.same_signer(staged, installed)
            return res
        except subprocess.CalledProcessError:
            raise ValueError(f"{staged} is not signed as {installed}: macOS would ask for every permission again") from None

    def has_quarantine(self, app: Path) -> bool:
        return bool(self._meta(app).get("quarantined", False))

    def clear_quarantine(self, app: Path):
        m = self._meta(app)
        m["quarantined"] = False
        (Path(app) / "meta.json").write_text(json.dumps(m))

    def lay(self, source: Path, place: Path):
        self.verify(source)
        place.mkdir(parents=True)
        (place / "meta.json").write_text((Path(source) / "meta.json").read_text())

    def exchange(self, one: Path, other: Path):
        between = self.at / f".swap-{os.getpid()}-{real_time.monotonic_ns()}"
        Path(one).rename(between)
        Path(other).rename(one)
        between.rename(other)


def clean_env_and_bad_after():
    """Item 1: HOME from login record, clean TMPDIR/PATH, no caller env poisoning; bad --after refused before apart()."""
    pw = pwd.getpwuid(os.getuid())
    saved = dict(os.environ)
    try:
        os.environ.update({
            "HOME": "/tmp/poisoned-ai-home",
            "TMPDIR": "/tmp/poisoned-ai-tmpdir",
            "USER": "poisoned-user",
            "LOGNAME": "poisoned-logname",
            "SHELL": "/tmp/poisoned-shell",
            "PATH": "/tmp/poisoned-bin:/usr/bin",
            "DYLD_INSERT_LIBRARIES": "/tmp/evil.dylib",
            "PYTHONPATH": "/tmp/evil-py",
            "NEXUS_CALLER_SECRET": "leaked",
        })
        env = tool.clean_environment()
        assert env["HOME"] == pw.pw_dir, env
        assert env["USER"] == pw.pw_name and env["LOGNAME"] == pw.pw_name, env
        assert env["TMPDIR"] != "/tmp/poisoned-ai-tmpdir", env
        assert env["PATH"] == "/usr/bin:/bin:/usr/sbin:/sbin", env
        assert set(env) == {"HOME", "USER", "LOGNAME", "SHELL", "TMPDIR", "PATH"}, env
    finally:
        os.environ.clear()
        os.environ.update(saved)

    with tempfile.TemporaryDirectory() as at:
        at = Path(at)
        state, installed, new, kept = at / "state", at / "Nexus.app", at / "New.app", at / "updates"
        (state / "store").mkdir(parents=True)
        for app in (installed, new):
            app.mkdir()
        for bad_after in ("-1", "nan"):
            r = subprocess.run(
                [sys.executable, "-I", str(TOOL_PATH), "go", str(new),
                 "--installed", str(installed), "--state", str(state), "--dir", str(kept), "--after", bad_after],
                env={**os.environ, "HOME": str(at / "fake-home"), "TMPDIR": str(at / "fake-tmp")},
                capture_output=True, text=True, timeout=30,
            )
            assert r.returncode == 1 and "--after must be 0 or more seconds" in r.stderr, r
            assert_true_start_command(r.stderr.strip().splitlines()[-1])
    print("ok   Item 1: clean login-record environment and invalid --after refused with start command")


def plain_open_fallback_and_timeout():
    """Item 2a: time limit on /usr/bin/open and plain-open fallback when --stdout/--stderr fails or times out."""
    with tempfile.TemporaryDirectory() as at:
        at = Path(at)
        state, installed, kept = at / "state", at / "Nexus.app", at / "updates"
        (state / "store").mkdir(parents=True)
        installed.mkdir()
        kept.mkdir()
        u = tool.Update(SimpleNamespace(installed=installed, state=state, dir=kept, open_with=None))

        calls = []
        orig_run = tool.subprocess.run

        def fake_run(cmd, **kw):
            if cmd and cmd[0] == "/usr/bin/open":
                calls.append((list(cmd), kw.get("timeout"), kw.get("env")))
                if "--stdout" in cmd:
                    if len(calls) == 1:
                        return SimpleNamespace(returncode=1, stdout="", stderr="LSOpenURLsWithRole() failed -10810")
                    raise subprocess.TimeoutExpired(cmd, kw["timeout"])
                return SimpleNamespace(returncode=0, stdout="", stderr="")
            return orig_run(cmd, **kw)

        said = []
        os.write = lambda fd, b: said.append(b.decode()) or len(b)
        tool.subprocess.run = fake_run
        try:
            why1 = u.start(kept / "nexus.log")
            why2 = u.start(kept / "nexus.log")
        finally:
            tool.subprocess.run = orig_run
            os.write = write
        assert why1 == "" and why2 == "", (why1, why2)
        assert len(calls) == 4, calls
        assert "--stdout" in calls[0][0] and "--stdout" not in calls[1][0], calls[:2]
        assert "--stdout" in calls[2][0] and "--stdout" not in calls[3][0], calls[2:]
        pw_home = pwd.getpwuid(os.getuid()).pw_dir
        for _, timeout_val, env_val in calls:
            assert timeout_val == tool.OPEN_LIMIT == 120, timeout_val
            assert env_val["HOME"] == pw_home, env_val
        assert any("trying without one" in line for line in said), said
    print("ok   Item 2a: /usr/bin/open 120 s timeout and plain-open fallback")


def quarantine_policy():
    """Item 2b: quarantine refused before anything ends on ad-hoc/mismatched apps, cleared on our own signed app only."""
    with tempfile.TemporaryDirectory() as at:
        at = Path(at)
        standin = SignedStandIn(at)
        state, installed, kept = at / "state", at / "Nexus.app", at / "updates"
        (state / "store").mkdir(parents=True)
        kept.mkdir()

        # 1. Ad-hoc quarantined candidate -> refused in look() while Nexus stays up.
        standin.write_app(installed, "old", signer="adhoc", quarantined=False)
        q_adhoc = standin.write_app(at / "q-adhoc.app", "new", signer="adhoc", quarantined=True)
        u = tool.Update(SimpleNamespace(installed=installed, state=state, dir=kept, open_with=None))
        u.tool = standin
        u.running = lambda: 42
        ended = []
        u.end = lambda pid: ended.append(pid)
        try:
            u.look(q_adhoc)
            raise AssertionError("ad-hoc quarantined app was not refused")
        except tool.Stop as e:
            assert "quarantine is cleared on our own signed app only" in str(e), e
        assert ended == [] and standin.has_quarantine(q_adhoc), "nexus was touched or source mutated"

        # 2. Certificate-signed matching-signer quarantined candidate -> accepted, quarantine cleared on copy before end/swap.
        shutil.rmtree(installed)
        standin.write_app(installed, "old-cert", signer="cert-A", quarantined=False)
        q_cert = standin.write_app(at / "q-cert.app", "new-cert", signer="cert-A", quarantined=True)
        runs = ["old-cert"]
        u2 = tool.Update(SimpleNamespace(installed=installed, state=state, dir=kept, open_with=None))
        u2.tool = standin
        u2.running = lambda: 42 if runs[0] else 0
        u2.end = lambda pid: runs.__setitem__(0, None)
        u2.open_and_watch = lambda: (runs.__setitem__(0, standin._meta(installed)["build"]) or "")
        u2.look(q_cert)
        os.write = lambda fd, b: len(b)
        try:
            code = u2.run(q_cert, True)
        finally:
            os.write = write
        assert code == 0 and runs[0] == "new-cert", (code, runs)
        assert not standin.has_quarantine(installed), "quarantine remained on installed app"
        assert standin.has_quarantine(q_cert), "source NEW.app was mutated instead of copied"

        # 3. Damaged quarantined candidate -> refused with clear quarantine sentence before stopping.
        q_bad = standin.write_app(at / "q-bad.app", "bad", signer="cert-A", quarantined=True, whole=False)
        try:
            u2.look(q_bad)
            raise AssertionError("damaged quarantined app was not refused")
        except tool.Stop as e:
            assert "quarantine is cleared on our own signed app only" in str(e), e
    print("ok   Item 2b: quarantine cleared on our own signed app only, refused before stopping otherwise")


def _hold_flock_subprocess(target: Path, write_bytes: bytes = None, suspend: bool = False):
    code = "\n".join([
        "import fcntl, os, sys, time",
        "p = sys.argv[1]",
        "fd = os.open(p, os.O_RDWR | os.O_CREAT, 0o600) if sys.argv[2] == 'file' else os.open(p, os.O_RDONLY)",
        "if sys.argv[3]:",
        "    os.ftruncate(fd, 0)",
        "    if sys.argv[3] != 'EMPTY':",
        "        os.write(fd, sys.argv[3].encode())",
        "fcntl.flock(fd, fcntl.LOCK_EX)",
        "print('LOCKED', flush=True)",
        "time.sleep(120)",
    ])
    kind = "dir" if target.is_dir() else "file"
    payload = "" if write_bytes is None else ("EMPTY" if write_bytes == b"" else write_bytes.decode())
    proc = subprocess.Popen([sys.executable, "-I", "-c", code, str(target), kind, payload],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    assert proc.stdout.readline().strip() == "LOCKED"
    if suspend:
        proc.send_signal(signal.SIGSTOP)
        until = real_time.monotonic() + 5
        while real_time.monotonic() < until:
            st = subprocess.run(["/bin/ps", "-o", "stat=", f"-p{proc.pid}"], capture_output=True, text=True).stdout.strip()
            if st.startswith("T"):
                break
            real_time.sleep(0.05)
    return proc


def _reap(proc: subprocess.Popen):
    if proc is None:
        return
    try:
        proc.send_signal(signal.SIGCONT)
    except OSError:
        pass
    try:
        proc.kill()
    except OSError:
        pass
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        pass


def store_holders_and_double_open_failure():
    """Item 3: <state>/store holder checked before & after, named by process (+ suspended); rollback ends OLD.app's failed try."""
    with tempfile.TemporaryDirectory() as at:
        at = Path(at)
        standin = SignedStandIn(at)
        state, installed, new, kept = at / "state", at / "Nexus.app", at / "New.app", at / "updates"
        (state / "store").mkdir(parents=True)
        kept.mkdir()
        standin.write_app(installed, "old", signer="cert-A")
        standin.write_app(new, "new", signer="cert-A")

        # 3a. Orphan suspended process holds <state>/store while Nexus is down -> named with pid + suspended, kill -CONT && kill command.
        orphan = _hold_flock_subprocess(state / "store", suspend=True)
        try:
            u = tool.Update(SimpleNamespace(installed=installed, state=state, dir=kept, open_with=None,
                                            cli_installed=True, cli_state=True, cli_dir=True))
            u.tool = standin
            try:
                u.look(new)
                raise AssertionError("orphan store holder was not refused")
            except tool.Stop as e:
                msg = str(e)
                assert f"pid {orphan.pid}" in msg and "suspended" in msg, msg
            assert u.nexus_runs() == 0
            cmd = u.start_command(new_candidate=new)
            assert cmd.startswith(f"kill -CONT {orphan.pid} && kill {orphan.pid} && "), cmd
            assert_true_start_command(cmd)
        finally:
            _reap(orphan)

        # 3b. Unrelated process holds <state>/store while Nexus parent holds client.sock.lock -> refused before stopping Nexus.
        parent_proc = _hold_flock_subprocess(state / "client.sock.lock", write_bytes=b"placeholder")
        # rewrite its own pid into client.sock.lock
        (state / "client.sock.lock").write_text(f"{parent_proc.pid}\n")
        outsider = _hold_flock_subprocess(state / "store")
        try:
            u2 = tool.Update(SimpleNamespace(installed=installed, state=state, dir=kept, open_with=None))
            u2.tool = standin
            try:
                u2.look(new)
                raise AssertionError("unrelated store holder alongside running nexus was not refused")
            except tool.Stop as e:
                assert f"held by another process than nexus (process {parent_proc.pid})" in str(e) and f"pid {outsider.pid}" in str(e), e
            assert parent_proc.poll() is None, "running nexus was killed on pre-check"
        finally:
            _reap(outsider)
            _reap(parent_proc)

        # 3c. Both NEW.app and OLD.app fail to stay up on rollback: rollback ends OLD.app's failed try properly and prints start command.
        leaked = []

        def spawn_broken():
            child = _hold_flock_subprocess(state / "client.sock.lock", write_bytes=b"123\n")
            (state / "client.sock.lock").write_text(f"{child.pid}\n")
            leaked.append(child)
            u3.try_pids.add(child.pid)
            return "its server or its window did not start"

        u3 = tool.Update(SimpleNamespace(installed=installed, state=state, dir=kept, open_with=None,
                                         cli_installed=True, cli_state=True, cli_dir=True))
        u3.tool = standin
        u3.open_and_watch = spawn_broken
        lines = []
        os.write = lambda fd, b: lines.append(b.decode()) or len(b)
        try:
            code = u3.run(new, True)
        finally:
            os.write = write
            for p_child in leaked:
                _reap(p_child)
        assert code == 1 and len(leaked) == 2, (code, len(leaked))
        assert not tool.any_there([p_child.pid for p_child in leaked]), "OLD.app's failed try was left running after rollback failure"
        assert tool.holder(state) == 0, "client.sock.lock still held after rollback ended failed try"
        assert standin._meta(installed)["build"] == "old", "OLD.app was not restored"
        full_out = "".join(lines).strip().splitlines()
        assert any("NEXUS IS NOT UP" in l for l in full_out), full_out
        assert_true_start_command(full_out[-1])
    print("ok   Item 3: store holders named before & after, and failed rollback ends OLD.app's failed try properly")


def zero_byte_lock_unknown_and_rollback():
    """Item 4: 0-byte client.sock.lock is 'unknown' (-1), never 'running', and rollback happens in any case."""
    with tempfile.TemporaryDirectory() as at:
        at = Path(at)
        standin = SignedStandIn(at)
        state, installed, new, kept = at / "state", at / "Nexus.app", at / "New.app", at / "updates"
        (state / "store").mkdir(parents=True)
        kept.mkdir()
        standin.write_app(installed, "old", signer="cert-A")
        standin.write_app(new, "new", signer="cert-A")

        # 4a. Pre-check: 0-byte held lock -> holder == UNKNOWN_HOLDER (-1), nexus_runs() == 0, refused with start command.
        zero_holder = _hold_flock_subprocess(state / "client.sock.lock", write_bytes=b"")
        try:
            assert tool.holder(state) == tool.UNKNOWN_HOLDER == -1
            u = tool.Update(SimpleNamespace(installed=installed, state=state, dir=kept, open_with=None,
                                            cli_installed=True, cli_state=True, cli_dir=True))
            u.tool = standin
            assert u.nexus_runs() == 0
            try:
                u._poll_running(tries=2)
                raise AssertionError("0-byte lock was counted as running")
            except tool.Stop as e:
                assert "unknown (0-byte" in str(e) and f"pid {zero_holder.pid}" in str(e), e
            cmd = u.start_command(new_candidate=new)
            assert f"kill {zero_holder.pid} && " in cmd, cmd
            assert_true_start_command(cmd)
        finally:
            _reap(zero_holder)

        # 4b. During update: NEW.app leaves a held 0-byte client.sock.lock on startup -> rollback still runs, kills it, restores OLD.app!
        bad_child = [None]
        runs = ["old"]

        def open_zero_on_new():
            cur = standin._meta(installed)["build"]
            if cur == "new":
                bad_child[0] = _hold_flock_subprocess(state / "client.sock.lock", write_bytes=b"")
                u2.try_pids.add(bad_child[0].pid)
                return "it did not start (client.sock.lock is unknown (0-byte lock))"
            runs[0] = cur
            return ""

        u2 = tool.Update(SimpleNamespace(installed=installed, state=state, dir=kept, open_with=None))
        u2.tool = standin
        u2.open_and_watch = open_zero_on_new
        lines = []
        os.write = lambda fd, b: lines.append(b.decode()) or len(b)
        try:
            code = u2.run(new, True)
        finally:
            os.write = write
            _reap(bad_child[0])
        assert code == 1 and runs[0] == "old", (code, runs, lines)
        assert bad_child[0] is not None and not tool.any_there([bad_child[0].pid]), "0-byte lock holder survived rollback"
        assert standin._meta(installed)["build"] == "old"
        assert any("WENT BACK" in l for l in lines), lines
    print("ok   Item 4: 0-byte lock file is 'unknown' (never running), and rollback executes in any case")


def before_json_timing_and_installed_already():
    """Item 5 & 6D: before.json written only after exchange (pins installed hash), earlier record kept on failure; 'installed already' reports running & back."""
    with tempfile.TemporaryDirectory() as at:
        at = Path(at)
        standin = SignedStandIn(at)
        state, installed, v2_2, v2_3, kept = at / "state", at / "Nexus.app", at / "v2.2.app", at / "v2.3.app", at / "updates"
        (state / "store").mkdir(parents=True)
        kept.mkdir()
        standin.write_app(installed, "2.0.1", signer="cert-A")
        standin.write_app(v2_2, "2.0.2", signer="cert-A")
        standin.write_app(v2_3, "2.0.3", signer="cert-A")

        runs = ["2.0.1"]
        u = tool.Update(SimpleNamespace(installed=installed, state=state, dir=kept, open_with=None,
                                        cli_installed=True, cli_state=True, cli_dir=True))
        u.tool = standin
        u.running = lambda: 77 if runs[0] else 0
        u.end = lambda pid: runs.__setitem__(0, None)
        u.open_and_watch = lambda: (runs.__setitem__(0, standin._meta(installed)["build"]) or "")

        # Update 1: 2.0.1 -> 2.0.2 succeeds; before.json pins build AND installed hash.
        os.write = lambda fd, b: len(b)
        try:
            assert u.run(v2_2, True) == 0
        finally:
            os.write = write
        rec1_raw = u.record.read_text()
        rec1 = json.loads(rec1_raw)
        assert rec1["build"] == "CDHash=2.0.1" and rec1["installed"] == "CDHash=2.0.2", rec1
        kept1_path = Path(rec1["app"])
        assert kept1_path.is_dir() and standin._meta(kept1_path)["build"] == "2.0.1"

        # Update 2a: fails in lay() before exchange -> before.json and kept1_path untouched!
        orig_lay = standin.lay

        def fail_lay(source, place):
            assert u.record.read_text() == rec1_raw, "before.json changed before exchange"
            raise OSError(errno.ENOSPC, "disk full during copy")

        standin.lay = fail_lay
        try:
            try:
                u.run(v2_3, True)
                raise AssertionError("lay failure did not raise")
            except OSError:
                pass
        finally:
            standin.lay = orig_lay
        assert u.record.read_text() == rec1_raw and kept1_path.is_dir()

        # Update 2b: fails in exchange() -> before.json and kept1_path still untouched, and 2.0.2 reopened!
        orig_ex = standin.exchange

        def fail_ex(one, other):
            assert u.record.read_text() == rec1_raw, "before.json written before exchange completed"
            raise OSError(errno.EPERM, "exchange refused")

        standin.exchange = fail_ex
        os.write = lambda fd, b: len(b)
        try:
            assert u.run(v2_3, True) == 1
        finally:
            standin.exchange = orig_ex
            os.write = write
        assert u.record.read_text() == rec1_raw and kept1_path.is_dir() and runs[0] == "2.0.2"

        # 'installed already' when Nexus runs vs when Nexus does not run:
        try:
            u.look(v2_2)
            raise AssertionError("same build not refused")
        except tool.Stop as e:
            assert "nexus runs (process 77)" in str(e) and " back " in f" {e} ", e

        runs[0] = None
        try:
            u.look(v2_2)
            raise AssertionError("same build not refused when down")
        except tool.Stop as e:
            assert "nexus does not run" in str(e) and "back" in str(e), e
        assert_true_start_command(u.start_command(new_candidate=v2_2))
    print("ok   Item 5 & 6D: before.json written after exchange, pins installed hash, and 'installed already' reports state & back")


def same_second_go_preserves_backup():
    """Aurora Item 1: a second `go` in the exact same wall-clock second never collides with or removes the previous backup."""
    orig_strftime = tool.time.strftime
    tool.time.strftime = lambda fmt, *a: "20261229-190000" if "%Y" in fmt else orig_strftime(fmt, *a)
    try:
        with tempfile.TemporaryDirectory() as at:
            at = Path(at)
            standin = SignedStandIn(at)
            state, installed, mid, bad, kept = at / "state", at / "Nexus.app", at / "mid.app", at / "bad.app", at / "updates"
            (state / "store").mkdir(parents=True)
            kept.mkdir()
            standin.write_app(installed, "2.0.1", signer="cert-A")
            standin.write_app(mid, "2.0.2", signer="cert-A")
            standin.write_app(bad, "2.0.3-bad", signer="cert-A")

            runs = ["2.0.1"]
            u = tool.Update(SimpleNamespace(installed=installed, state=state, dir=kept, open_with=None))
            u.tool = standin
            u.running = lambda: 9 if runs[0] else 0
            u.end = lambda pid: runs.__setitem__(0, None)

            def open_sim():
                b = standin._meta(installed)["build"]
                if b == "2.0.3-bad":
                    runs[0] = None
                    return "it did not start"
                runs[0] = b
                return ""

            u.open_and_watch = open_sim
            os.write = lambda fd, b: len(b)
            try:
                assert u.run(mid, True) == 0
                first_rec = json.loads(u.record.read_text())
                first_kept = Path(first_rec["app"])
                assert first_kept.name == "nexus-20261229-190000.app"
                assert first_kept.is_dir() and standin._meta(first_kept)["build"] == "2.0.1"

                # Second `go` in the exact same second fails & rolls back -> first_kept and before.json MUST survive!
                assert u.run(bad, True) == 1
                assert first_kept.is_dir() and standin._meta(first_kept)["build"] == "2.0.1", "previous backup was deleted!"
                assert json.loads(u.record.read_text()) == first_rec
                assert runs[0] == "2.0.2"

                # Direct guard in forget(): even if passed the recorded backup path, forget() refuses to rmtree it.
                u.forget(json.dumps(first_rec), first_kept)
                assert first_kept.is_dir() and standin._meta(first_kept)["build"] == "2.0.1"
            finally:
                os.write = write
    finally:
        tool.time.strftime = orig_strftime
    print("ok   Aurora Item 1: same-second `go` allocates distinct backup name and forget() never deletes prior backup")


def refuses_while_v1_runs_and_shared_lock():
    """Item 6B & 6D: refuses while v1 runs in nexus-switch's words; one shared nexus-app.lock whatever --dir says."""
    with tempfile.TemporaryDirectory() as at:
        at = Path(at)
        state = at / "v2"
        v1_store = at / "v1/store"
        (state / "store").mkdir(parents=True)
        v1_store.mkdir(parents=True)
        installed, new = at / "Nexus.app", at / "New.app"
        installed.mkdir()
        new.mkdir()

        # 6B: Lock v1/store -> nexus-update refuses in nexus-switch's exact words ("v1 runs again").
        v1_holder = _hold_flock_subprocess(v1_store)
        try:
            r = subprocess.run(
                [sys.executable, "-I", str(TOOL_PATH), "go", str(new),
                 "--installed", str(installed), "--state", str(state), "--dir", str(at / "dir-a")],
                capture_output=True, text=True, timeout=30,
            )
            assert r.returncode == 1 and "v1 runs again" in r.stderr, r
            # Because v1 IS a running nexus, no extra start command is printed!
            assert len(r.stderr.strip().splitlines()) == 1, r.stderr
        finally:
            _reap(v1_holder)

        # 6D: Two calls with completely different --dir values contend on the exact same shared nexus-app.lock!
        beside_a = tool.shared_lock_beside(state)
        assert (beside_a.parent / "nexus-app.lock") == (at / "nexus-app.lock"), beside_a
        lock_handle = tool.only_one(beside_a, "nexus-update")
        try:
            r2 = subprocess.run(
                [sys.executable, "-I", str(TOOL_PATH), "go", str(new),
                 "--installed", str(installed), "--state", str(state), "--dir", str(at / "completely-different-dir")],
                capture_output=True, text=True, timeout=30,
            )
            assert r2.returncode == 1 and "one of the two at a time may" in r2.stderr, r2
        finally:
            lock_handle.close()

        # Also check production-named `.nexus-v2` state puts lock in `<fake_home>/.nexus/nexus-app.lock` (never real ~/.nexus).
        fake_home = at / "fake-login-home"
        prod_like_state = fake_home / ".nexus-v2"
        prod_like_state.mkdir(parents=True)
        beside_prod = tool.shared_lock_beside(prod_like_state)
        assert (beside_prod.parent / "nexus-app.lock") == (fake_home / ".nexus/nexus-app.lock"), beside_prod
    print("ok   Item 6B & 6D: refuses while v1 runs in nexus-switch's words, and shares one lock whatever --dir says")


def symmetric_signer_and_app_discovery():
    """Item 7: symmetric same_signer both ways on `go`, and finds installed app as nexus-switch does."""
    with tempfile.TemporaryDirectory() as at:
        at = Path(at)
        standin = SignedStandIn(at)
        state, installed, kept = at / "state", at / "Nexus.app", at / "updates"
        (state / "store").mkdir(parents=True)
        kept.mkdir()

        for s_inst, s_new in (("adhoc", "cert-A"), ("cert-A", "adhoc"), ("cert-A", "cert-B")):
            shutil.rmtree(installed, ignore_errors=True)
            cand = at / f"cand-{s_inst}-{s_new}.app"
            standin.write_app(installed, "b1", signer=s_inst)
            standin.write_app(cand, "b2", signer=s_new)
            u = tool.Update(SimpleNamespace(installed=installed, state=state, dir=kept, open_with=None))
            u.tool = standin
            u.running = lambda: 11
            try:
                u.look(cand)
                raise AssertionError(f"asymmetric/mismatched signer {s_inst} -> {s_new} was not refused")
            except ValueError as e:
                assert "not signed as" in str(e), e

        # App discovery via nexus-switch's installed_app using login_home() (tested against fake home, never real ~/Applications).
        fake_home = at / "fake-home"
        (fake_home / "Applications/Nexus.app").mkdir(parents=True)
        orig_login_home = tool.login_home
        orig_sw_inst = tool._SWITCH.installed_app

        def scoped_installed_app():
            # Exercise HOME restoration and delegation without touching host /Applications
            assert os.environ["HOME"] == str(fake_home)
            found = [p for p in (fake_home / "Applications/nexus.app", fake_home / "Applications/Nexus.app") if p.is_dir()]
            if len(found) > 1:
                raise tool.Stop("nexus is installed twice")
            return str(found[0] if found else fake_home / "Applications/nexus.app")

        tool.login_home = lambda: fake_home
        tool._SWITCH.installed_app = scoped_installed_app
        had_home = os.environ.get("HOME")
        os.environ["HOME"] = "/tmp/caller-poison-home"
        try:
            discovered = tool.find_installed_app()
            assert discovered == fake_home / "Applications/Nexus.app", discovered
            assert os.environ["HOME"] == "/tmp/caller-poison-home", "caller os.environ['HOME'] was not restored"
        finally:
            tool.login_home = orig_login_home
            tool._SWITCH.installed_app = orig_sw_inst
            if had_home is None:
                os.environ.pop("HOME", None)
            else:
                os.environ["HOME"] = had_home
    print("ok   Item 7: symmetric same-signer both ways and installed-app discovery via nexus-switch")


def way_back_with_damaged_missing_changed_and_cut_renames():
    """Rowan's `back` addendum: on `back`, only KEPT app is verified; installed may be damaged, missing, changed, or cut mid-rename."""
    with tempfile.TemporaryDirectory() as at:
        at = Path(at)
        standin = SignedStandIn(at)
        state, installed, new, third, kept = (
            at / "state", at / "apps/Nexus.app", at / "new.app", at / "third.app", at / "updates"
        )
        (state / "store").mkdir(parents=True)
        installed.parent.mkdir(parents=True)
        kept.mkdir()
        standin.write_app(installed, "2.0.1", signer="cert-A")
        standin.write_app(new, "2.0.2", signer="cert-A")
        standin.write_app(third, "2.0.3", signer="cert-B")

        runs = ["2.0.1"]

        def make_updater():
            u = tool.Update(SimpleNamespace(installed=installed, state=state, dir=kept, open_with=None,
                                            cli_installed=True, cli_state=True, cli_dir=True))
            u.tool = standin
            u.running = lambda: 15 if runs[0] else 0
            u.end = lambda pid: runs.__setitem__(0, None)
            u.open_and_watch = lambda: (runs.__setitem__(0, standin._meta(installed)["build"]) or "")
            return u

        os.write = lambda fd, b: len(b)
        try:
            # 1. Damaged installed app -> `look_back` & `run(..., False)` succeed and bring 2.0.1 back up!
            u = make_updater()
            assert u.run(new, True) == 0 and runs[0] == "2.0.2"
            standin.write_app(installed, "2.0.2-corrupt", signer="cert-A", whole=False)
            runs[0] = None
            # Golden Rule check: start_command when installed is damaged and before.json is whole recommends `back`!
            assert u.start_command() == u.back_command(), u.start_command()
            target_kept = u.before()
            u.look_back(target_kept)
            assert u.run(target_kept, False) == 0
            assert runs[0] == "2.0.1" and standin._meta(installed)["build"] == "2.0.1"
            assert not u.record.exists(), "before.json must not point at the damaged app moved aside"

            # 2. Missing (deleted) installed app -> `back` succeeds and brings 2.0.1 back up!
            assert u.run(new, True) == 0 and runs[0] == "2.0.2"
            shutil.rmtree(installed)
            runs[0] = None
            assert not installed.exists()
            target_kept = u.before()
            u.look_back(target_kept)
            assert u.run(target_kept, False) == 0
            assert runs[0] == "2.0.1" and installed.is_dir() and standin._meta(installed)["build"] == "2.0.1"

            # 3. Changed installed app (different build & different signer!) -> `back` puts 2.0.1 back AND keeps `third` for forward toggle!
            assert u.run(new, True) == 0 and runs[0] == "2.0.2"
            shutil.rmtree(installed)
            standin.write_app(installed, "2.0.3", signer="cert-B")
            runs[0] = "2.0.3"
            target_kept = u.before()
            u.look_back(target_kept)
            assert u.run(target_kept, False) == 0
            assert runs[0] == "2.0.1" and standin._meta(installed)["build"] == "2.0.1"
            # Toggle forward again to 2.0.3 via `back`!
            target_kept2 = u.before()
            u.look_back(target_kept2)
            assert u.run(target_kept2, False) == 0
            assert runs[0] == "2.0.3" and standin._meta(installed)["build"] == "2.0.3"

            # 4. Cut between Rename 1 (`installed -> aside`) and Rename 2 (`kept -> installed`):
            #    second `nexus-update back` finishes cleanly and even recovers `aside` into before.json!
            shutil.rmtree(installed)
            standin.write_app(installed, "2.0.1", signer="cert-A")
            runs[0] = "2.0.1"
            assert u.run(new, True) == 0 and runs[0] == "2.0.2"
            orig_rename = tool.os.rename
            rename_calls = [0]

            class SimulatedSigkill(BaseException):
                pass

            def cut_after_first_rename(src_p, dst_p):
                rename_calls[0] += 1
                orig_rename(src_p, dst_p)
                if rename_calls[0] == 1:
                    raise SimulatedSigkill("SIMULATED_SIGKILL_BETWEEN_RENAMES")

            target_kept3 = u.before()
            tool.os.rename = cut_after_first_rename
            try:
                try:
                    u.run(target_kept3, False)
                    raise AssertionError("cut did not stop run_back")
                except SimulatedSigkill:
                    pass
            finally:
                tool.os.rename = orig_rename

            # Verify mid-cut disk state: installed is gone, kept is still at before.json's path, before.json untouched!
            assert not installed.exists() and target_kept3.is_dir() and u.record.is_file()
            # Second try of `back` finishes Rename 2 and starts 2.0.1!
            resumed_kept = u.before()
            u.look_back(resumed_kept)
            assert u.run(resumed_kept, False) == 0
            assert runs[0] == "2.0.1" and installed.is_dir() and standin._meta(installed)["build"] == "2.0.1"
            # And recovered `2.0.2` aside so another `back` toggles forward to 2.0.2!
            forward_kept = u.before()
            assert u.run(forward_kept, False) == 0 and runs[0] == "2.0.2"
        finally:
            os.write = write
    print("ok   Rowan's back addendum: damaged, missing, changed installed app, and cut between two renames")

hangs()
one_at_a_time()
log_that_fails()
exchange_that_fails()
watch_that_fails()
look_that_fails()
clean_env_and_bad_after()
plain_open_fallback_and_timeout()
quarantine_policy()
store_holders_and_double_open_failure()
zero_byte_lock_unknown_and_rollback()
before_json_timing_and_installed_already()
same_second_go_preserves_backup()
refuses_while_v1_runs_and_shared_lock()
symmetric_signer_and_app_discovery()
way_back_with_damaged_missing_changed_and_cut_renames()
print("nexus_update_faults_test: passed")
