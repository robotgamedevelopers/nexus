"""tools/nexus-switch: go, lift and back over a made-up v1, with v2's real import and server, and made-up apps and windows.

usage: nexus_switch_test.py <nexus-engine> <app_engine_import_accept> <source root> <scratch directory> [case]...
What stands in for the system's own (osascript, codesign, open, nexus-server, nexus-update-client) is this file with --way: each
"nexus" is a process that holds the lock the real one holds. Every case begins and ends with v1 up as it was, and needs no other.
"""
import fcntl
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import resource
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ends_with_test import watch

# left-over: the made-up v1 is one. disk: the room it asks for is for a real directory.
KNOWN = ("left-over disk no-definition no-server-config no-mas-bandwidth no-program sign-in-again starts-afresh "
         "start-afresh walls").split()


def plist(app):
    return re.search(r"<string>(.*)</string>", (app / "Contents/Info.plist").read_text())[1]


def plist_of(version):
    return ('<?xml version="1.0"?><plist version="1.0"><dict><key>CFBundleShortVersionString'
            f"</key><string>{version}</string></dict></plist>")


def hold(at, gone, *program):
    """Holds a lock, with its number in it, until TERM or until the file `gone` is gone."""
    fd = os.open(at, os.O_RDONLY if os.path.isdir(at) else os.O_RDWR | os.O_CREAT, 0o600)
    stop = []
    root = Path(os.environ["R"])
    signal.signal(signal.SIGTERM, lambda *_: None if (root / "deaf").exists() else stop.append(1))
    fcntl.flock(fd, fcntl.LOCK_EX)
    if not os.path.isdir(at):
        os.ftruncate(fd, 0)
        os.write(fd, b"%d\n" % os.getpid())
    child = subprocess.Popen(program) if program else None
    while not stop and (gone == "-" or os.path.exists(gone)):
        time.sleep(0.05)
    if child:
        child.terminate()
        child.wait()
    if not os.path.isdir(at):
        os.ftruncate(fd, 0)
        os.close(fd)
        time.sleep(1)       # its lock is free, and the process is there a moment longer
        while (root / "lingers").exists():
            time.sleep(0.05)


def held(path):
    try:
        fd = os.open(path, os.O_RDONLY)
    except FileNotFoundError:
        return False
    try:
        fcntl.flock(fd, fcntl.LOCK_SH | fcntl.LOCK_NB)
        return False
    except OSError:
        return True
    finally:
        os.close(fd)


def wait(done, what):
    until = time.monotonic() + 30
    while not done():
        assert time.monotonic() < until, what
        time.sleep(0.1)


def apart(root, *words):
    subprocess.Popen([sys.executable, "-I", __file__, "--hold", str(root), *map(str, words)], stdin=subprocess.DEVNULL,
                     stdout=open(root / "apart.log", "ab"), stderr=subprocess.STDOUT, start_new_session=True)


def way(root, what, words):
    if what == "quit":
        (root / "window.up").unlink(missing_ok=True)
    elif what == "stop":
        if not (root / "nostop").exists():
            (root / "server.up").unlink(missing_ok=True)
    elif what == "start":
        (root / "server.up").touch()
        apart(root, root / "v1/store", root / "server.up")
    elif what == "sign":
        if "-r-" in words:
            print('designated => identifier "x"')
        elif (root / "badsign").exists() and (root / "badsign").read_text() in words[-1]:
            sys.exit("a sealed resource is missing or invalid")
    elif what == "update":
        if words == ["--help"]:
            print("--keep")
            return
        # As the real one: what is kept is written over by nothing else.
        keep, app, installed = Path(words[1]), Path(words[2]), Path(words[3])
        if keep.exists() and plist(installed) == plist(app):
            return
        if keep.exists() and plist(keep) == plist(installed):
            shutil.rmtree(installed)
            shutil.copytree(app, installed)
            return
        if keep.exists() and plist(keep) != plist(app):
            sys.exit(f"another app is kept at {keep}, and is not written over: name another place")
        if not keep.exists():
            shutil.copytree(app, keep)
        installed.rename(root / "between.app")
        keep.rename(installed)
        (root / "between.app").rename(keep)
    elif what == "click":       # somebody opens v2's app, when its state is aside and v1 does not run yet
        (root / "click").unlink()
        (root / "v2").mkdir()
        apart(root, root / "v2/client.sock.lock", "-")
        wait(lambda: held(root / "v2/client.sock.lock"), "the click opened nothing")
    elif what == "launchctl":   # the login item: `loaded` is there while launchd has it
        loaded = root / "loaded"
        if words[0] == "bootstrap":
            app = Path(plistlib.loads(Path(words[-1]).read_bytes())["ProgramArguments"][0]).parents[2]
            loaded.touch()
            way(root, "open", [app])
        elif not loaded.exists():
            sys.exit(113)
        elif words[0] == "bootout":
            loaded.unlink()
            lock = root / "v2/client.sock.lock"
            if held(lock):
                os.kill(int(lock.read_text()), signal.SIGTERM)
    elif what == "open":
        app = Path(words[-1])
        if plist(app).startswith("1"):
            (root / "window.up").touch()
            apart(root, root / "client", root / "window.up")
        else:
            if (root / "slow").exists():
                apart(root, "--later", 5)
            else:
                v2(root)


def v2(root):
    apart(root, root / "v2/client.sock.lock", "-", root / "bin/nexus-engine", "ssp-server", "--state-dir", root / "v2",
          "--repo-root", (root / "source").resolve(), "--port", "0", "--ready-file", root / "ready", "--max-ms", "300000")


def main(engine, accept, source, scratch, *names):
    for tool in ("nexus-switch", "nexus-update", "nexus-update-client", "nexus-deploy-main"):  # run by their names on the day
        assert os.access(source / "tools" / tool, os.X_OK), f"tools/{tool} is not a program: its executable bit is gone"
    with tempfile.TemporaryDirectory(dir=scratch) as at:
        root = Path(at).resolve()
        _end = watch(root)
        # The machine as these tests have it: their own processes, a home and an environment of their own, whatever else runs there.
        (root / "ps").mkdir()
        (root / "ps/ps").write_text(f"""#!/bin/sh
case " $* " in *" -p "*) exec /bin/ps "$@";; esac
[ -e '{root}/click' ] && [ ! -e '{root}/v2' ] && '{sys.executable}' -I '{Path(__file__).resolve()}' --way '{root}' click
all=$(/bin/ps "$@")
printf '%s\\n' "$all" | grep -F -e '{root}/'
""")
        (root / "ps/ps").chmod(0o700)
        kept = {name: os.environ[name] for name in ("PATH", "LANG", "TMPDIR", "USER", "LOGNAME", "SHELL") if name in os.environ}
        os.environ.clear()
        os.environ.update(kept, PATH=f"{root}/ps:{kept.get('PATH', '/usr/bin:/bin')}", HOME=str(root / "home"))
        for folder in ("bin", "home/Applications", "client", "built", "guard/git-hooks"):
            (root / folder).mkdir(parents=True)
        for program in (engine, accept, source / "app/tests/engine_import_accept.py"):
            shutil.copy2(program, root / "bin")
        (root / "source").symlink_to(source.resolve())
        (root / "guard/git-hooks/pre-push").write_text("#!/bin/sh\n")
        subprocess.run([root / "bin/app_engine_import_accept", "fixture-live", root / "v1"], check=True, stdout=subprocess.DEVNULL)
        installed = root / "home/Applications/nexus.app"
        for app, version in ((installed, "1.0.80"), (root / "built/Nexus.app", "2.0.0")):
            (app / "Contents/MacOS").mkdir(parents=True)
            (app / "Contents/_CodeSignature").mkdir()
            (app / "Contents/_CodeSignature/CodeResources").write_text(version)
            (app / "Contents/Info.plist").write_text(plist_of(version))
        me = f"{sys.executable} -I {Path(__file__).resolve()} --way {root}"
        ways = [f"--way={name}={me} {what}" for name, what in (("quit-window", "quit"), ("stop-v1", "stop"), ("start-v1", "start"),
                ("open-app", "open"), ("launchctl", "launchctl"), ("codesign", "sign"), ("update-client", "update"))]
        begin = ["--v1", root / "v1", "--home", root / "home", "--client", root / "client", "--to", root / "v2", "--bin", root / "bin",
                 "--push-guard", root / "guard", "--app", root / "built/Nexus.app", "--installed", installed,
                 *[word for name in KNOWN for word in ("--accept", name)]]

        def switch(verb, *words, room=None, script=source / "tools/nexus-switch", ways=ways):
            def full():
                resource.setrlimit(resource.RLIMIT_FSIZE, (room, room))
            r = subprocess.run([sys.executable, "-I", str(script), verb, "--work", str(root / "work"),
                                *(map(str, begin) if verb == "go" else ()), *(ways if verb != "lift" else ()), *map(str, words)],
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=300,
                               preexec_fn=full if room is not None else None)
            assert "Traceback" not in r.stdout, r.stdout
            return r.returncode, r.stdout

        def right(result, *words):
            assert result[0] == 0 and all(word in result[1] for word in words), f"exit {result[0]}\n{result[1]}"

        def stops(result, *words):
            assert result[0] == 1 and "STOPPED: " in result[1] and all(word in result[1] for word in words), f"exit {result[0]}\n{result[1]}"

        def picture():
            return {str(p.relative_to(root / "v1")): hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted((root / "v1").rglob("*"))
                    if p.is_file() and not p.is_symlink() and p.name != "server.log"}

        def v1_up():
            until = time.monotonic() + 20
            while not (held(root / "v1/store") and held(root / "client")):
                assert time.monotonic() < until, "v1 is not up"
                time.sleep(0.1)

        def back_on_v1():
            v1_up()
            assert plist(installed) == "1.0.80" and not (root / "v2").exists(), "v2 is still in its place"
            now = picture()
            assert now == was, "v1 changed: " + ", ".join(sorted({name for name, _ in set(was.items()) ^ set(now.items())}))

        def there_and_back():
            stops(switch("go", room=0), "the disk is full", "free some room")
            v1_up()
            print("ok   go on a full disk: it stops before v1 is touched", flush=True)

            right(switch("go"), "SWITCHED", "every AI is held")
            assert plist(installed) == "2.0.0" and not held(root / "v1/store") and held(root / "v2/store")
            item = root / "home/Library/LaunchAgents/com.robotgamedevelopers.nexus-client.plist"
            assert item.exists() and (root / "loaded").exists(), "launchd does not have v2's app"
            right(switch("lift"), "LIFTED: v2 took the word")
            right(switch("back"), "BACK on v1")
            back_on_v1()
            assert not item.exists() and not (root / "loaded").exists(), "launchd has v2's app still"
            print("ok   go, lift and back", flush=True)

        def left_over():
            right(switch("go"), "SWITCHED")
            left = subprocess.Popen([sys.executable, "-I", "-c", "import time; time.sleep(600)", str(root / "v2/work")])
            stops(switch("back", "--way=patience=2"), "1 processes of it, or that name its directory, are left", f"pids {left.pid}.", "NO NEXUS RUNS NOW")
            assert not held(root / "v1/store") and (root / "v2").is_dir()
            left.kill()
            left.wait()
            right(switch("back"), "BACK on v1")
            back_on_v1()
            print("ok   back with a process left over: its number is said, and once it is gone back goes on", flush=True)

        def hangs():
            right(switch("go"), "SWITCHED")
            (root / "deaf").touch()
            for _ in range(2):
                result = switch("back", "--way=patience=2")
                stops(result, "v2 did not end in 2 s", "nothing else was changed")
                assert held(root / "v2/store") and not held(root / "v1/store")
            pids = re.search(r"\(pids ([0-9 ]+)\)", result[1])[1]
            assert len(pids.split()) == 2, pids
            # One that is gone from the list of processes, while its lock is let go only two seconds later.
            lock = subprocess.Popen([sys.executable, "-I", "-c", "import fcntl, os, sys, time; os.chdir(sys.stdin.readline().strip()); "
                                     "f = os.open('store', os.O_RDONLY); fcntl.flock(f, fcntl.LOCK_EX); time.sleep(2)"],
                                    stdin=subprocess.PIPE, text=True)
            lock.stdin.write(f"{root / 'v2'}\n")
            lock.stdin.close()
            right(switch("back", "--stop-v2", "kill -9 " + pids), "BACK on v1")
            lock.wait()
            (root / "deaf").unlink()
            back_on_v1()
            print("ok   back with a v2 that hangs", flush=True)

        def lingers():
            right(switch("go"), "SWITCHED")
            app = int((root / "v2/client.sock.lock").read_text())
            (root / "lingers").touch()
            for _ in range(2):      # the second one finds no lock held, and knows the process all the same
                stops(switch("back", "--way=patience=3"), f"its process (pid {app}) is there still", f"--stop-v2 'kill -9 {app}'",
                      "NO NEXUS RUNS NOW")
                assert not held(root / "v2/client.sock.lock") and not held(root / "v1/store") and plist(installed) == "2.0.0"
            right(switch("back", "--stop-v2", f"kill -9 {app}"), "BACK on v1")
            (root / "lingers").unlink()
            back_on_v1()
            print("ok   back with v2's process there after its state is let go: it is waited for, and named", flush=True)

        def no_app():
            right(switch("go"), "SWITCHED")
            os.kill(int((root / "v2/client.sock.lock").read_text()), signal.SIGKILL)
            result = switch("back", "--way=patience=2")
            stops(result, "v2's server runs without its app", "nothing else was changed")
            server = re.search(r"--stop-v2 '(kill [0-9 ]+)'", result[1])[1]
            right(switch("back", "--stop-v2", server), "BACK on v1")
            back_on_v1()
            print("ok   back with v2's app gone and its server left", flush=True)

        def lifted():
            right(switch("go"), "SWITCHED")
            right(switch("lift"), "LIFTED: v2 took the word")
            left = subprocess.Popen([sys.executable, "-I", "-c", "import time; time.sleep(600)", str(root / "v2/work")])
            result = switch("back", "--way=patience=2")
            stops(result, f"pids {left.pid}.", "NO NEXUS RUNS NOW", "type `back` again")
            assert "type `go`" not in result[1], result[1]
            left.kill()
            left.wait()
            right(switch("back"), "BACK on v1")
            back_on_v1()
            print("ok   the same after lift, where go is no way on", flush=True)

        def late():
            (root / "slow").touch()
            stops(switch("go", "--way=patience=2"), "v2 does not run")
            (root / "slow").unlink()
            until = time.monotonic() + 30
            while not (root / "v2/store").is_dir() or not held(root / "v2/store"):
                assert time.monotonic() < until, "v2 did not come"
                time.sleep(0.1)
            right(switch("lift"), "homes:", "LIFTED: v2 took the word")
            right(switch("back"), "BACK on v1")
            back_on_v1()
            print("ok   a v2 that comes later than go waits: lift goes on with it", flush=True)

        def full():
            right(switch("go"), "SWITCHED")
            result = switch("back", room=0)
            stops(result, "the disk is full")
            assert held(root / "v2/store") and "NO NEXUS" not in result[1], "v2 was ended, with no room to go back"
            os.kill(int((root / "v2/client.sock.lock").read_text()), signal.SIGTERM)
            until = time.monotonic() + 30
            while held(root / "v2/store") or held(root / "v2/client.sock.lock"):
                assert time.monotonic() < until, "v2 did not end"
                time.sleep(0.1)
            time.sleep(1.5)
            stops(switch("back", room=0), "the disk is full", "NO NEXUS RUNS NOW")
            right(switch("back"), "BACK on v1")
            back_on_v1()
            # Room for what is noted of the steps, and too little for v2's store. The programs are kept already.
            result = switch("go", room=4 * (root / "work/state.json").stat().st_size)
            stops(result, "v1-counted: nexus-engine import exited")     # found by the import that is tried first, with v1 up
            assert held(root / "v1/store") and held(root / "client") and "NO NEXUS" not in result[1], result[1]
            # And one that fills only then.
            real = root / "engine"
            (root / "bin/nexus-engine").rename(real)
            (root / "bin/nexus-engine").write_text(f'#!/bin/sh\ncase "$*" in "import --from"*"--to {root}/v2 "*) ulimit -f 4;; esac\nexec "{real}" "$@"\n')
            (root / "bin/nexus-engine").chmod(0o700)
            stops(switch("go"), "v1's server: stop", "nexus-engine import exited", "NO NEXUS RUNS NOW")
            (root / "bin/nexus-engine").unlink()
            real.rename(root / "bin/nexus-engine")
            right(switch("back"), "BACK on v1")
            back_on_v1()
            print("ok   back on a full disk, and back after a go that a full disk stopped with v1 ended", flush=True)

        def opened():
            right(switch("go"), "SWITCHED")
            (root / "click").touch()
            stops(switch("back", "--way=patience=2"), "nexus was opened meanwhile (pids ", "`back` again ends it")
            assert held(root / "v2/client.sock.lock") and not held(root / "v1/store"), "v1 was started beside v2"
            right(switch("back"), "BACK on v1")
            back_on_v1()
            right(switch("go"), "SWITCHED")
            # One that has only just been started: it holds nothing yet.
            app = subprocess.Popen([sys.executable, "-I", "-c", "import time; time.sleep(600)", str(installed / "Contents/MacOS/Nexus")])
            stops(switch("back", "--way=patience=2"), f"nexus was opened meanwhile (pids {app.pid})", "NO NEXUS RUNS NOW")
            assert not held(root / "v1/store") and not (root / "v2").exists()
            app.kill()
            app.wait()
            right(switch("back"), "BACK on v1")
            back_on_v1()
            print("ok   v2 opened while back is at work: v1 is not started beside it", flush=True)

        def one_at_a_time():
            right(switch("go"), "SWITCHED")
            with open(root / "nexus-app.lock", "r+") as lock:
                assert "nexus-switch (process " in lock.read()
                fcntl.flock(lock, fcntl.LOCK_EX)
                lock.seek(0)
                lock.truncate()
                lock.write("nexus-update (process 7)\n")
                lock.flush()
                stops(switch("back"), "nexus-update (process 7) works")
                r = subprocess.run([sys.executable, "-I", source / "tools/nexus-update", "go", root / "built/Nexus.app", "--installed", installed,
                                    "--state", root / "v2", "--dir", root / "updates"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                assert r.returncode == 1 and "NOT UPDATED: nexus-update (process 7) works" in r.stdout, r.stdout
            assert held(root / "v2/store") and held(root / "v2/client.sock.lock")
            # One that was suspended, with Control-Z, holds the locks.
            first = subprocess.Popen([sys.executable, "-I", source / "tools/nexus-switch", "back", "--work", root / "work", *ways],
                                     stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            said = first.stdout.readline()
            first.send_signal(signal.SIGSTOP)
            try:
                stops(switch("back"), f"another nexus-switch (process {first.pid}) works in", "Type `fg`")
            finally:
                first.send_signal(signal.SIGCONT)
            said += first.stdout.read()
            right((first.wait(), said), "BACK on v1")
            back_on_v1()
            print("ok   nexus-switch and nexus-update: one at a time, and one that was suspended is named", flush=True)

        def old_copy():
            """A window of v1 from an old copy of the app: it would start v1's server again."""
            def copy(of):
                return subprocess.Popen([sys.executable, "-I", "-c", "import time; time.sleep(120)", f"{of}/.nexus-prev-1.app/Contents/MacOS/nexus"])
            others = [copy("/elsewhere") for _ in range(14)]    # as another test on this machine may have
            olds = [copy(installed.parent)]
            try:
                for more in (0, 13):
                    olds += [copy(installed.parent) for _ in range(more)]
                    result = switch("go")
                    stops(result, "other-app: another nexus runs (pids ", "one of v1 could start v1's server again")
                    named, _, left = re.search(r"another nexus runs \(pids ([0-9 ]+?)( and ([0-9]+) more)?\)", result[1]).groups()
                    assert set(named.split()) <= {str(old.pid) for old in olds} and len(named.split()) + int(left or 0) == len(olds), result[1]
                    assert held(root / "v1/store") and held(root / "client"), "v1 was ended"
            finally:
                for p in others + olds:
                    p.kill()
                    p.wait()
            print("ok   a window of an old copy of v1 is named before v1 is ended", flush=True)

        def again():
            nonlocal was
            look = lambda: subprocess.run([sys.executable, "-I", source / "tools/nexus-switch", "look", "--work", root / "work-look", *map(str, begin)],
                                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            right(switch("go"), "SWITCHED")
            r = look()
            right((r.returncode, r.stdout), "v2 runs, its AIs held", "LOOKED: v1 does not run")
            way(root, "start", [])
            wait(lambda: held(root / "v1/store"), "v1 did not start")
            r = look()
            assert r.returncode == 1 and "V1 RUNS AGAIN" in r.stdout, r.stdout
            for verb, says in (("lift", "v1 runs again"), ("go", "v1 runs again"), ("back", "v1 runs: nothing is put back under it")):
                result = switch(verb)
                stops(result, says, "current/bin/nexus-server stop`, then `back`")
                assert "NO NEXUS" not in result[1], result[1]
            (root / "v1/by-an-ai").write_text("new")
            way(root, "stop", [])
            wait(lambda: not held(root / "v1/store"), "v1 did not end")
            stops(switch("lift"), "1 entries of v1's directory were changed", "by-an-ai", "`back`, then `go` brings it")
            was = picture()
            right(switch("back"), "BACK on v1")
            back_on_v1()
            right(switch("go"), "SWITCHED")
            right(switch("lift"), "LIFTED: v2 took the word")
            right(switch("back"), "BACK on v1")
            back_on_v1()
            print("ok   v1 that ran again after the switch: lift refuses, and back and go bring what is new", flush=True)

        def known():
            """What was changed in v1 may be accepted, but never its store or a login; and v1 beside a lifted v2 that is down."""
            nonlocal was
            right(switch("go"), "SWITCHED")
            for name in ("store/by-v1", "accounts/by-v1"):
                made = not (root / "v1" / name).parent.exists()
                (root / "v1" / name).parent.mkdir(exist_ok=True)
                (root / "v1" / name).write_text("new")
                result = switch("lift", "--accept", "v1-changed")
                stops(result, "its store or its logins are not as they were", name, "`back`, then `go` brings it")
                assert "[accepted]" not in result[1] and (root / "v2/store").is_dir(), result[1]
                (root / "v1" / name).unlink()
                if made:
                    (root / "v1" / name).parent.rmdir()
            (root / "v1/by-hand").write_text("new")
            right(switch("lift", "--accept", "v1-changed"), "by-hand   [accepted]", "LIFTED: v2 took the word")
            was = picture()
            os.kill(int((root / "v2/client.sock.lock").read_text()), signal.SIGTERM)
            wait(lambda: not held(root / "v2/store") and not held(root / "v2/client.sock.lock"), "v2 did not end")
            way(root, "start", [])
            wait(lambda: held(root / "v1/store"), "v1 did not start")
            result = switch("go")
            stops(result, "v1 runs again", "then `back`, then `go`")
            assert "as you would any day" not in result[1], result[1]
            way(root, "stop", [])
            wait(lambda: not held(root / "v1/store"), "v1 did not end")
            stops(switch("go"), "start it as you would any day")
            right(switch("back"), "BACK on v1")
            back_on_v1()
            print("ok   what lift accepts of v1's changes, and v1 beside a lifted v2 that is down", flush=True)

        def broken():
            """What nobody thought of ends in words, and says whether a nexus runs."""
            right(switch("go"), "SWITCHED")
            stamps, state, way_of = root / "work/stamps.v1", root / "work/state.json", root / "work/state.json.new"
            stamps.write_text("{")
            way_of.mkdir()
            result = switch("back")
            stops(result, "IsADirectoryError", "fault.txt", "in `back` after the step `homes`", "v1 is as it was: ")   # by its bytes, without the stamps
            assert held(root / "v2/store") and "NO NEXUS" not in result[1], result[1]
            os.kill(int((root / "v2/client.sock.lock").read_text()), signal.SIGTERM)
            wait(lambda: not held(root / "v2/store") and not held(root / "v2/client.sock.lock"), "v2 did not end")
            stops(switch("back"), "IsADirectoryError", "NO NEXUS RUNS NOW")
            way_of.rmdir()
            kept, second = state.read_text(), root / "work/state.json.2"
            state.write_text("{")
            second.write_text("")
            stops(switch("back"), "state.json", "does not read", "SWITCH-STEPS.md, G")
            second.write_text(kept)
            right(switch("back"), "taken from the second copy of these notes", "BACK on v1")
            back_on_v1()
            print("ok   an error nobody thought of: said in words; and a list that does not read stops no way back", flush=True)

        def stuck():
            """An engine that never answers, and Control-C."""
            real = root / "engine"
            (root / "bin/nexus-engine").rename(real)
            (root / "bin/nexus-engine").write_text(f'#!/bin/sh\ncase "$*" in "import --from"*"--to {root}/v2 "*) [ -e "{root}/stuck" ] && exec sleep 600;; esac\n'
                                                   f'exec "{real}" "$@"\n')
            (root / "bin/nexus-engine").chmod(0o700)
            (root / "stuck").touch()
            stops(switch("go", "--way=limit=15"), "nexus-engine import --from did not answer in 15 s", "NO NEXUS RUNS NOW")
            go = subprocess.Popen([sys.executable, "-I", source / "tools/nexus-switch", "go", "--work", root / "work", *map(str, begin), *ways],
                                  stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            said = ""
            for line in go.stdout:
                said += line
                if line == "import:\n":
                    time.sleep(1)
                    go.send_signal(signal.SIGINT)
            stops((go.wait(), said), "STOPPED: interrupted", "NO NEXUS RUNS NOW")
            assert "Traceback" not in said, said
            (root / "stuck").unlink()
            right(switch("go"), "SWITCHED")
            right(switch("back"), "BACK on v1")
            back_on_v1()
            print("ok   an engine that never answers, and Control-C: said in words, and go goes on", flush=True)

        def drive_away():
            """The directory with the checkout and the build is gone: back works from the copies go keeps."""
            right(switch("go"), "SWITCHED")
            (root / "bin").rename(root / "away")
            kept = root / "work/bin"
            assert all((kept / name).is_file() for name in ("nexus-switch", "nexus-update-client", "nexus-update"))
            r = subprocess.run([sys.executable, "-I", kept / "nexus-update-client", "--help"], stdout=subprocess.PIPE, text=True)
            assert r.returncode == 0 and "--keep" in r.stdout
            right(switch("back", script=kept / "nexus-switch"), "BACK on v1")
            (root / "away").rename(root / "bin")
            back_on_v1()
            print("ok   back without the checkout and the build", flush=True)

        def rehearsal():
            """The rehearsal on a copy, with v1 up: behind the wall where there is one, and else without any program it would refuse."""
            words = ["--v1", root / "v1", "--home", root / "home", "--client", root / "client", "--bin", root / "bin", "--push-guard", root / "guard",
                     "--serve", "2", *([] if sys.platform == "darwin" else ["--no-wall"])]
            (root / "nothing").mkdir()
            r = subprocess.run([sys.executable, "-I", source / "tools/nexus-switch", "rehearse", "--work", root / "rehearsal", *words],
                               env={**os.environ, "PATH": str(root / "nothing")}, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True)
            right((r.returncode, r.stdout), "=== the way back", "v1's copy is byte for byte as it was", "REHEARSED", "the copy is removed")
            assert "Traceback" not in r.stdout and not (root / "rehearsal").exists(), r.stdout
            assert held(root / "v1/store") and held(root / "client") and not (root / "v2").exists()
            back_on_v1()

            # For a drive: an AI's memory that is elsewhere is copied without what may be a login, and without its links.
            ais = root / "v1/nexus-config/ais.json"
            as_it_was, roster = ais.read_bytes(), json.loads(ais.read_text())
            ai = roster["ais"][0]
            live = root / "live-memory"
            (live / "sub").mkdir(parents=True)
            for name in ("login-notes.md", "sub/one.md", "api-token.txt"):
                (live / name).write_text("made up")
            (live / "way-out").symlink_to(root / "home")
            ai["memory"] = str(live)
            ais.write_text(json.dumps(roster))
            try:
                r = subprocess.run([sys.executable, "-I", source / "tools/nexus-switch", "rehearse", "--work", root / "drive", *words,
                                    "--work-root", root / "drive/rooms"], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                right((r.returncode, r.stdout), f"not copied of {ai['name']}'s memory: ", "READY FOR A DRIVE")
                came = sorted(str(p.relative_to(root / "drive/rooms" / ai["name"] / "memory")) for p in (root / "drive/rooms" / ai["name"] / "memory").rglob("*"))
                assert came == ["login-notes.md", "sub", "sub/one.md"], came
            finally:
                ais.write_bytes(as_it_was)
                shutil.rmtree(root / "drive", ignore_errors=True)
            back_on_v1()
            print("ok   the rehearsal on a copy, with v1 up", flush=True)

        def updated():
            """A back that was not finished, go, an update of v2, and back; and what back refuses for, with v2 up."""
            right(switch("go"), "SWITCHED")
            (root / "click").touch()
            stops(switch("back", "--way=patience=2"), "nexus was opened meanwhile")
            opened = (root / "v2/client.sock.lock").read_text().strip()
            os.kill(int(opened), signal.SIGTERM)
            wait(lambda: subprocess.run(["/bin/ps", "-o", "stat=", "-p", opened], stdout=subprocess.PIPE, text=True).stdout.strip()[:1] in ("", "Z"),
                 "the one that was opened did not end")
            right(switch("go"), "SWITCHED")
            for file, new in (("Info.plist", plist_of("2.0.1")), ("_CodeSignature/CodeResources", "2.0.1")):
                (installed / "Contents" / file).write_text(new)
            right(switch("back"), "BACK on v1")
            back_on_v1()
            assert {"2.0.0", "2.0.1"} <= {plist(app) for app in (root / "work").glob("app-v2-*.app")}, "an app of v2's was written over"

            right(switch("go"), "SWITCHED")
            state = json.loads((root / "work/state.json").read_text())
            kept, programs = Path(state["kept"]), root / "work/bin"

            def refused(*says):
                result = switch("back")
                stops(result, "Nothing was changed, and v2 is as it was", *says)
                assert held(root / "v2/store") and held(root / "v2/client.sock.lock") and "NO NEXUS" not in result[1], result[1]
            (root / "badsign").write_text("app-v1-")
            refused("is not whole as it was signed", "a sealed resource")
            (root / "badsign").unlink()
            kept.rename(root / "away.app")
            refused("is not there as the app v1 had (1.0.80)")
            os.kill(int((root / "v2/client.sock.lock").read_text()), signal.SIGTERM)
            wait(lambda: not held(root / "v2/store") and not held(root / "v2/client.sock.lock"), "v2 did not end")
            result = switch("back")
            stops(result, "is not there as the app v1 had", "Nothing was changed, and no nexus runs", "NO NEXUS RUNS NOW")
            assert "v2 is as it was" not in result[1], result[1]
            (root / "away.app").rename(kept)
            # And what it goes past: v2's own app changed, and the programs of the build away.
            programs.rename(root / "programs")
            (root / "bin").rename(root / "away")
            (installed / "Contents/written").write_text("into it")
            (root / "badsign").write_text("nexus.app")
            right(switch("back"), "BACK on v1")
            (root / "badsign").unlink()
            (root / "away").rename(root / "bin")
            back_on_v1()
            right(switch("go"), "SWITCHED")
            installed.rename(root / "trash.app")
            right(switch("back"), "BACK on v1")
            back_on_v1()
            print("ok   back after an update of v2 and a back that was not finished; and what it refuses for, with v2 up", flush=True)

        def restore_cut():
            """back --restore, cut at each of its steps, and back again, which finishes it. v1's program is its own here."""
            nonlocal was
            if not os.path.lexists(root / "v1/current"):
                (root / "v1/current").symlink_to("builds/by-test")
            (root / "v1/builds/by-test/bin").mkdir(parents=True)
            (root / "v1/builds/by-test/formats").write_text("format store-record 3 3\nformat store-snapshot 4 4\n")
            place = root / "v1" / os.readlink(root / "v1/current") / "bin"
            place.mkdir(parents=True, exist_ok=True)
            (place / "nexus-server").write_text(f"#!/bin/sh\nexec {me} start\n")
            (place / "nexus-server").chmod(0o700)
            was = picture()
            own = [w for w in ways if not w.startswith("--way=start-v1=")]
            right(switch("go", ways=own), "SWITCHED")
            os.kill(int((root / "v2/client.sock.lock").read_text()), signal.SIGTERM)
            wait(lambda: not held(root / "v2/store") and not held(root / "v2/client.sock.lock"), "v2 did not end")
            time.sleep(1.5)
            (root / "v1/by-hand").write_text("new since the switch")
            parts = ("v1", "v2", "v2-vault-wrap", "work", "home")
            for part in parts:
                if (root / part).exists():
                    subprocess.run(["/bin/cp", "-Rp", root / part, root / f"as-{part}"])     # but for a socket
            # The script itself, ended as by a power cut at the given one of its renames, or of the directories it makes, from the
            # first step of the restore on.
            cut = root / "cut.py"
            cut.write_text("""import os, sys
script, what, at = sys.argv[1], sys.argv[2], int(sys.argv[3])
sys.argv = [script] + sys.argv[4:]
begun = [0]
def counted(name):
    real = getattr(os, name)
    def call(*a, **k):
        if name == "rename" and "restored-" in str(a[1]) and not begun[0]:
            if what == "rename" and at == 0:
                os._exit(9)
            begun[0] = 1
            return after(real(*a, **k), name)
        return after(real(*a, **k), name) if begun[0] else real(*a, **k)
    return call
def after(result, name):
    if name == what:
        begun[0] += 1
        if begun[0] > at:
            os._exit(9)
    return result
os.rename, os.makedirs = counted("rename"), counted("makedirs")
exec(compile(open(script).read(), script, "exec"), {"__name__": "__main__", "__file__": script})
""")
            cuts = 0
            for what, at in [("makedirs", 1), ("makedirs", 4), *(("rename", n) for n in range(40))]:
                r = subprocess.run([sys.executable, "-I", cut, source / "tools/nexus-switch", what, str(at), "back", "--restore", "--work", root / "work", *own],
                                   stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                if r.returncode != 9:
                    right((r.returncode, r.stdout), "BACK on v1")
                    back_on_v1()
                    break
                cuts += 1
                restoring = json.loads((root / "work/state.json").read_text()).get("restoring")
                result = switch("back", ways=own)
                assert "NOT all as at" not in result[1], result[1]
                if restoring:
                    right(result, "BACK on v1", "a --restore was cut: going on with it")
                    back_on_v1()
                else:       # cut later than the restore: as it changed the apps, or once v1's server was asked to start
                    assert result[0] == 0 or "v1 runs: nothing is put back under it" in result[1], result[1]
                    wait(lambda: held(root / "v1/store"), "v1 is not up")
                    assert plist(installed) == "1.0.80" and picture() == was
                way(root, "quit", [])
                way(root, "stop", [])
                wait(lambda: not held(root / "v1/store") and not held(root / "client"), "v1 did not end")
                time.sleep(1.2)
                for part in parts:
                    shutil.rmtree(root / part, ignore_errors=True)
                    if (root / f"as-{part}").exists():
                        subprocess.run(["/bin/cp", "-Rp", root / f"as-{part}", root / part])
            assert cuts >= 7, cuts
            back_on_v1()
            print(f"ok   back --restore cut at each of {cuts} steps, and finished by back", flush=True)

        def log_damaged():
            """v1's store/log broken, with a whole record behind the damage: found before v1 is ended; and no hindrance on the way back."""
            log = root / "v1/store/log"
            good = log.read_bytes()

            def record(num, payload):
                size, tail = struct.pack("<I", len(payload)), struct.pack("<Q", num) + payload
                crc = 0xFFFFFFFF
                for byte in size + tail:
                    crc ^= byte
                    for _ in range(8):
                        crc = (crc >> 1) ^ (0x82F63B78 & -(crc & 1))
                return size + struct.pack("<I", crc ^ 0xFFFFFFFF) + tail
            snapshot = struct.unpack("<4sIQ", (root / "v1/store/snapshot").read_bytes()[:16])[2]
            last, at = snapshot, 0
            while at < len(good):
                size, _crc, last = struct.unpack_from("<IIQ", good, at)
                at += 16 + size
            first = record(snapshot + 1, b"never read")
            bad = first[:-1] + bytes([first[-1] ^ 0x5A]) + record(snapshot + 2, b"never read")
            log.write_bytes(bad)
            result = switch("go")
            stops(result, "store-log: ", "store/log is damaged at byte 0, its first record, with whole records behind the damage", "do not restart it", "Leave it running")
            assert held(root / "v1/store") and held(root / "client") and "NO NEXUS" not in result[1], result[1]
            text = lambda s: struct.pack("<I", len(s)) + s
            log.write_bytes(good + record(last + 1, struct.pack("<BBQI", 3, 3, 1, 1) + bytes([9]) + text(b"never read") + text(b"") + struct.pack("<Q", 0)))
            result = switch("go", "--accept", "store-log")
            stops(result, "store-log: ", "store/log record", "is of kind 9, which this import does not know", "Leave it running")
            assert held(root / "v1/store") and held(root / "client") and "NO NEXUS" not in result[1], result[1]
            log.write_bytes(good)
            # A snapshot that is not whole, which v1 itself would not open again; and something else the import refuses.
            for name, change, says in (("store/snapshot", lambda b: b[:20] + bytes(4) + b[24:], ("store-log: ", "CRC", "do not restart it")),
                                       ("nexus-config/accounts.json", lambda b: b[:-3], ("v1-data: ", "accounts.json"))):
                at = root / "v1" / name
                whole = at.read_bytes()
                at.write_bytes(change(whole))
                result = switch("go", "--accept", "v1-data")
                assert result[0] == 1 and held(root / "v1/store") and held(root / "client") and "NO NEXUS" not in result[1], result[1]
                assert name != "store/snapshot" or all(s in result[1] for s in says), result[1]
                at.write_bytes(whole)
            right(switch("go"), "SWITCHED")
            log.write_bytes(bad)
            stops(switch("lift"), "its store or its logins are not as they were (store/log)")
            right(switch("back"), "v1 keeps them in store/log.cut.* when it starts", "BACK on v1")
            log.write_bytes(good)
            back_on_v1()
            print("ok   a damaged log of v1's: v1 is not ended for it, and back goes past it", flush=True)

        def two_readers():
            """The import and the counter both read v1 before it is ended, and have to agree: one that refuses, or sees something else, stops it with
            v1 up. (What the import alone refuses: log_damaged.)"""
            counter = root / "bin/engine_import_accept.py"
            whole = counter.read_text()
            for name in ("trial", "trial-vault-wrap"):     # of these names, and nobody's of this
                (root / "work" / name).mkdir(parents=True)
                (root / "work" / name / "kept").write_text("made by somebody else")
            for text, says in (("raise ValueError('a session has an ending this reader does not know')", "an ending this reader does not know"),
                               ("import subprocess, sys\nr = subprocess.run([sys.executable, '-I', %r, *sys.argv[1:]], stdout=subprocess.PIPE, text=True)\n"
                                "print(r.stdout.replace('entries person ', 'entries person 1'), end='')\nsys.exit(r.returncode)" % str(root / "counter.py"),
                                "do not see the same in v1: entries")):
                (root / "counter.py").write_text(whole)
                counter.write_text(text)
                result = switch("go", "--accept", "v1-counted")
                stops(result, "v1-counted: ", says)
                assert held(root / "v1/store") and held(root / "client") and "NO NEXUS" not in result[1], result[1]
                assert not list((root / "work").glob("trial-*")) and (root / "work/trial/kept").read_text() == (root / "work/trial-vault-wrap/kept").read_text()
            counter.write_text(whole)
            # Of a trial that was cut the next run removes what the notes say, and nothing that only has its name.
            state = json.loads((root / "work/state.json").read_text())
            for name, own in (("trial-1-cut", True), ("trial-1-another", False)):
                at = root / "work" / name
                at.mkdir()
                (at / "kept").write_text("kept")
                st = at.stat()
                for notes in ("state.json", "state.json.2"):
                    (root / "work" / notes).write_text(json.dumps({**state, "trial": {"at": str(at), "is": [st.st_dev, st.st_ino if own else 1]}}))
                (root / "guard-away").exists() or (root / "guard").rename(root / "guard-away")   # so that it stops there, with v1 up
                result = switch("go")
                assert result[0] == 1 and held(root / "v1/store") and at.exists() != own, result[1]
                assert own or "is left alone" in result[1], result[1]
            (root / "guard-away").rename(root / "guard")
            # With v1 down a look tries it all the same, and nothing of a login, a vault or v1's lock is in it.
            way(root, "quit", [])
            way(root, "stop", [])
            wait(lambda: not held(root / "v1/store") and not held(root / "client"), "v1 did not end")
            look = lambda: subprocess.run([sys.executable, "-I", source / "tools/nexus-switch", "look", "--work", root / "work-look", *map(str, begin)],
                                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            before = picture()
            r = look()
            assert "the import and the counter see the same in v1" in r.stdout and "v1-counted" not in r.stdout and picture() == before, r.stdout
            assert not (root / "work-look").exists() and "Traceback" not in r.stdout, r.stdout
            (root / "work-look").mkdir()
            (root / "work-look/kept").write_text("somebody's")
            r = look()
            assert r.returncode and "is there already, and no look that was cut left it" in r.stdout and (root / "work-look/kept").exists(), r.stdout
            (root / "work-look/kept").unlink()
            st = (root / "work-look").stat()
            (root / "work-look/state.json").write_text(json.dumps({"done": {}, "look": [st.st_dev, st.st_ino]}))
            (root / "work-look/lock").write_text("")
            r = look()
            assert "what a look that was cut left" in r.stdout and not (root / "work-look").exists(), r.stdout
            way(root, "start", [])
            way(root, "open", [str(installed)])
            v1_up()
            right(switch("go"), "the import and the counter see the same in v1", "SWITCHED")
            right(switch("back"), "BACK on v1")
            back_on_v1()
            print("ok   the import and the counter are asked before v1 is ended", flush=True)

        def secret_names():
            """The secrets v1's credentials.json names: one the import would lose, or a store that does not open, stops it with v1 up; one
            v1 has not either is only said."""
            names = root / "v1/nexus-config/credentials.json"
            as_it_was = names.read_bytes() if names.exists() else None
            names.write_text(json.dumps({"logins": {"team": {"account": "team", "secret": "LOST_TOKEN"}}, "default": {"github": "team"}}))
            names.chmod(0o600)
            store = root / "home/.config/nova-secrets"
            subprocess.run([root / "bin/app_engine_import_accept", "fixture", root / "made"], check=True, stdout=subprocess.DEVNULL)
            shutil.copytree(root / "made-home/.config/nova-secrets", store)
            seats = sorted(p for p in store.glob("*.key") if p.name != "recovery.key")
            good = seats[0].read_text()
            seats[0].write_text(good.replace("AGE-SECRET-KEY-", "AGE-NO-KEY-"))
            result = switch("go")
            stops(result, "secret-names: ", "does not open")
            assert held(root / "v1/store") and held(root / "client") and "NO NEXUS" not in result[1], result[1]
            seats[0].write_text(good)
            # One that does not parse, and with a program of the build gone and that accepted: asked all the same, and never accepted.
            whole, gone = names.read_text(), root / "bin/engine_import_accept.py"
            names.write_text("{")
            gone.rename(root / "gone.py")
            result = switch("go", "--accept", "programs", "--accept", "secret-names")
            stops(result, "secret-names: ", "credentials.json does not parse")
            assert held(root / "v1/store") and held(root / "client") and "NO NEXUS" not in result[1], result[1]
            (root / "gone.py").rename(gone)
            names.write_text(whole)
            # The import's own word that one is lost, which no made-up store brings about.
            engine = root / "bin/nexus-engine"
            real = engine.with_name("engine-of-the-test")
            engine.rename(real)
            engine.write_text(f'#!/bin/sh\ncase " $* " in *" --check-names "*) echo "import: secrets: ... v1 has: LOST_TOKEN for alder" >&2; exit 1;; esac\nexec "{real}" "$@"\n')
            engine.chmod(0o755)
            result = switch("go")
            stops(result, "secret-names: ", "LOST_TOKEN for alder")
            assert held(root / "v1/store") and held(root / "client") and "NO NEXUS" not in result[1], result[1]
            engine.unlink()
            real.rename(engine)
            right(switch("go"), "SWITCHED", "names LOST_TOKEN for ", "v1 already refuses what needs it")
            right(switch("back"), "BACK on v1")
            if as_it_was is None:
                names.unlink()
            else:
                names.write_bytes(as_it_was)
            shutil.rmtree(store)
            print("ok   the secrets credentials.json names: looked for before v1 is ended", flush=True)

        def rename_refused():
            """The system refuses one of the two renames that put v1's app back: no copy is made instead, and back again goes on."""
            refuse = root / "refuse.py"
            refuse.write_text("""import errno, os, sys
script, which = sys.argv[1], sys.argv[2]
sys.argv = [script] + sys.argv[3:]
real = os.rename
def rename(a, b, **k):
    if str((a, b)[which == "second"]).endswith("/Applications/nexus.app"):
        raise OSError(errno.EPERM, "Operation not permitted")
    return real(a, b, **k)
os.rename = rename
exec(compile(open(script).read(), script, "exec"), {"__name__": "__main__", "__file__": script})
""")

            def tree(app):
                return {str(p.relative_to(app)): p.read_bytes() for p in app.rglob("*") if p.is_file()}
            for which in ("first", "second"):
                right(switch("go"), "SWITCHED")
                kept = Path(json.loads((root / "work/state.json").read_text())["kept"])
                v1s, v2s, before = tree(kept), tree(installed), set((root / "work").glob("app-*.app"))
                r = subprocess.run([sys.executable, "-I", refuse, source / "tools/nexus-switch", which, "back", "--work", root / "work", *ways],
                                   stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                stops((r.returncode, r.stdout), "could not be renamed to", "Operation not permitted", "Both apps are whole", "NO NEXUS RUNS NOW")
                new = set((root / "work").glob("app-*.app")) - before
                assert f"v1's is {kept}, v2's {next(iter(new), installed)}. " in r.stdout, r.stdout
                assert len(new) == (which == "second") and installed.exists() == (which == "first"), new
                assert tree(kept) == v1s and tree(new.pop() if new else installed) == v2s, "an app is not whole"
                assert not held(root / "v1/store")
                right(switch("back"), "BACK on v1")
                back_on_v1()
                assert tree(installed) == v1s
            print("ok   a rename of the apps that is refused: both are whole, and back again goes on", flush=True)

        def memories():
            """What an AI wrote in v2 comes to v1, over nothing that was written since; and a back that was cut loses none of it."""
            nonlocal was
            ai = next((p.parent.name for p in sorted((root / "v1/ais").glob("*/memory"))), None)
            assert ai, "the made-up v1 has no AI with a memory"
            own = root / "v1/ais" / ai / "memory"
            (own / "note.md").write_text("at the switch")
            was = picture()
            right(switch("go"), "SWITCHED")
            right(switch("lift"), "LIFTED: v2 took the word")

            def of_v2():
                mark, at = root / "v2/ais" / ai / "memory-from-v1", root / "v2/ais" / ai / "memory"
                return at if at.is_dir() else Path(mark.read_text().split("\n")[0].strip())
            (of_v2() / "note.md").write_text("by v2")
            (own / "note.md").write_text("by v1")
            was = picture()
            right(switch("back"), "BACK on v1", f"{ai} 1 files")
            back_on_v1()
            right(switch("memories", ways=()), f"{ai}: 1 files brought into v1")
            twin = own / "note.md.from-v2"
            assert (own / "note.md").read_text() == "by v1" and twin.read_text() == "by v2"
            right(switch("memories", ways=()), f"{ai}: 0 files brought into v1")
            twin.write_text("by v2, and gone on with in v1")
            right(switch("memories", ways=()), f"{ai}: 1 files brought into v1")
            assert twin.read_text() == "by v2, and gone on with in v1" and (own / "note.md.from-v2.2").read_text() == "by v2"
            right(switch("memories", ways=()), f"{ai}: 0 files brought into v1")
            # A link in v1's memory is followed for nothing, not even to see that what is behind it is the same.
            away = Path(json.loads((root / "work/state.json").read_text())["memories"][ai])
            for at in (away / "sub", root / "elsewhere"):
                at.mkdir()
                (at / "linked.md").write_text("the same in both")
            (own / "sub").symlink_to(root / "elsewhere")
            os.mkfifo(own / "pipe.md.from-v2")
            (own / "pipe.md").write_text("by v1")
            (away / "pipe.md").write_text("by v2")
            stops(switch("memories", ways=()), f"{ai}: sub/linked.md is not brought, for a link is on its way", f"{ai}: 1 files brought into v1",
                  "INCOMPLETE: 1 files", f"{ai}: sub/linked.md")
            assert (own / "pipe.md.from-v2.2").read_text() == "by v2" and [p.name for p in (root / "elsewhere").iterdir()] == ["linked.md"]
            for p in (own / "sub", own / "pipe.md", own / "pipe.md.from-v2", own / "pipe.md.from-v2.2"):
                p.unlink()

            # back, ended as by a power cut just after it has moved v2's state, or an AI's memory, aside.
            cut = root / "cut_move.py"
            cut.write_text("""import os, sys
script, moved = sys.argv[1], sys.argv[2]
sys.argv = [script] + sys.argv[3:]
real = os.rename
def rename(a, b, **k):
    real(a, b, **k)
    if str(a) == moved:
        os._exit(9)
os.rename = rename
exec(compile(open(script).read(), script, "exec"), {"__name__": "__main__", "__file__": script})
""")
            for n in range(2):
                was = picture()
                right(switch("go"), "SWITCHED")
                right(switch("lift"), "LIFTED: v2 took the word")
                home = root / "a-home"
                if n:       # as v2 has it for an AI with a home: its memory there, and a mark in v2's state
                    shutil.move(of_v2(), home)
                    (root / "v2/ais" / ai / "memory-from-v1").write_text(f"{home}\n")
                (of_v2() / "late.md").write_text(f"in v2, time {n}")
                moved = home if n else root / "v2"
                r = subprocess.run([sys.executable, "-I", cut, source / "tools/nexus-switch", moved, "back", "--work", root / "work", *ways],
                                   stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
                assert r.returncode == 9 and not moved.exists(), r.stdout
                right(switch("back"), "BACK on v1", "MEMORIES: ", f"{ai} ")
                back_on_v1()
                right(switch("memories", ways=()), f"{ai}: ")
                assert (own / "late.md").read_text() == f"in v2, time {n}", "what the AI wrote in v2 is lost"
                (own / "late.md").unlink()
            print("ok   the AIs' memories of v2: over nothing newer, and found again after a back that was cut", flush=True)

        def restore_homes():
            """--restore brings the vendors' homes back too, as they were at the switch, and also once a back was finished; and a login
            written in them after the import holds up lift."""
            nonlocal was
            login = next((p for p in sorted((root / "v1/harness").glob("*/*/.codex/auth.json"))), None)
            if login is None:
                account = next(a["name"] for a in json.loads((root / "v1/nexus-config/accounts.json").read_text())["accounts"] if a["provider"] == "codex")
                login = root / "v1/harness/codex" / account / ".codex/auth.json"
                login.parent.mkdir(parents=True, exist_ok=True)
                login.write_text('{"made":"up"}')
                login.chmod(0o600)
            talk = root / "v1/harness/claude/made-up/projects/one.jsonl"
            talk.parent.mkdir(parents=True, exist_ok=True)
            talk.write_text("as at the switch")
            was, good = picture(), login.read_text()
            right(switch("go"), "SWITCHED")
            login.write_text('{"made":"up","again":true}')
            result = switch("lift", "--accept", "v1-changed")
            stops(result, "its store or its logins are not as they were", str(login.relative_to(root / "v1")))
            assert "again" not in result[1], "a login's text is printed"
            talk.unlink()
            right(switch("back", "--restore"), "BACK on v1", "v1: put back from the backup")
            back_on_v1()
            assert login.read_text() == good and talk.read_text() == "as at the switch"

            # The back was finished, and what is there is no good: --restore still does what it says, with v1 stopped.
            talk.write_text("damaged")
            stops(switch("back", "--restore"), "v1 runs: nothing is put back under it", "`back --restore` again")
            way(root, "quit", [])
            way(root, "stop", [])
            wait(lambda: not held(root / "v1/store") and not held(root / "client"), "v1 did not end")
            # And a plain one starts it on what is there, and says what of that is not as at the switch.
            (root / "v1/by-hand").write_text("new since the switch")
            state = json.loads((root / "work/state.json").read_text())
            (root / "work/state.json").write_text(json.dumps({**state, "v1_ended": True}))   # as where the first could not start it
            result = switch("back")
            right(result, "1 entries were changed since the switch", "by-hand", "BACK on v1", "NOT all as at the switch", "`back --restore`")
            assert "v1 is as it was" not in result[1], result[1]
            v1_up()
            way(root, "quit", [])
            way(root, "stop", [])
            wait(lambda: not held(root / "v1/store") and not held(root / "client"), "v1 did not end")
            right(switch("back", "--restore"), "v1: put back from the backup", "its harness", "byte for byte", "BACK on v1")
            back_on_v1()
            print("ok   --restore: the vendors' homes and their logins too, and after a finished back; lift sees a login that changed", flush=True)

        def stop_fails():
            (root / "nostop").touch()
            result = switch("go", "--way=patience=2")
            stops(result, "v1 did not stop", "Its server runs on: open nexus.app, and v1 is there")
            assert held(root / "v1/store") and "NO NEXUS" not in result[1], result[1]
            (root / "nostop").unlink()
            right(switch("go"), "SWITCHED")
            right(switch("back"), "BACK on v1")
            back_on_v1()
            print("ok   v1's server does not stop: it is there, and that is said", flush=True)

        every = {case.__name__: case for case in (there_and_back, left_over, hangs, lingers, no_app, lifted, late, full, opened, one_at_a_time, old_copy,
                                                     again, known, broken, stuck, drive_away, stop_fails, rehearsal, updated, restore_cut, rename_refused,
                                                     log_damaged, memories, restore_homes, secret_names, two_readers)}
        cases = [every[name] for name in names or every]
        way(root, "start", [])
        way(root, "open", [str(installed)])
        v1_up()
        was = picture()
        try:
            for case in cases:
                case()
        finally:
            for name in ("deaf", "lingers", "nostop", "window.up", "server.up"):
                (root / name).unlink(missing_ok=True)
            out = subprocess.run(["ps", "-axo", "pid=,command="], stdout=subprocess.PIPE, text=True).stdout
            for line in out.splitlines():
                if f"{root}/" in line and int(line.split()[0]) != os.getpid():
                    try:
                        os.kill(int(line.split()[0]), signal.SIGKILL)
                    except ProcessLookupError:
                        pass
            time.sleep(0.5)
    print("nexus_switch_test: passed")


if __name__ == "__main__":
    if sys.argv[1] == "--way":
        way(Path(sys.argv[2]), sys.argv[3], sys.argv[4:])
    elif sys.argv[1] == "--hold":
        os.environ["R"] = sys.argv[2]
        if sys.argv[3] == "--later":
            time.sleep(float(sys.argv[4]))
            v2(Path(sys.argv[2]))
        else:
            hold(sys.argv[3], sys.argv[4], *sys.argv[5:])
    else:
        main(*map(Path, sys.argv[1:5]), *sys.argv[5:])
