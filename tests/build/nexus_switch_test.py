"""tools/nexus-switch: go, lift and back over a made-up v1, with v2's real import and server, and made-up apps and windows.

usage: nexus_switch_test.py <nexus-engine> <app_engine_import_accept> <source root> <scratch directory> [case]...
What stands in for the system's own (osascript, codesign, open, nexus-server, nexus-update-client) is this file with --way: each
"nexus" is a process that holds the lock the real one holds. Every case begins and ends with v1 up as it was, and needs no other.
"""
import fcntl
import hashlib
import os
from pathlib import Path
import re
import resource
import shutil
import signal
import subprocess
import sys
import tempfile
import time

KNOWN = ("left-over window other-app no-definition no-server-config no-mas-bandwidth no-program sign-in-again starts-afresh "
         "start-afresh walls").split()


def plist(app):
    return re.search(r"<string>(.*)</string>", (app / "Contents/Info.plist").read_text())[1]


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


def apart(root, *words):
    subprocess.Popen([sys.executable, "-I", __file__, "--hold", str(root), *map(str, words)], stdin=subprocess.DEVNULL,
                     stdout=open(root / "apart.log", "ab"), stderr=subprocess.STDOUT, start_new_session=True)


def way(root, what, words):
    if what == "quit":
        (root / "window.up").unlink(missing_ok=True)
    elif what == "stop":
        (root / "server.up").unlink(missing_ok=True)
    elif what == "start":
        (root / "server.up").touch()
        apart(root, root / "v1/store", root / "server.up")
    elif what == "sign":
        if "-r-" in words:
            print('designated => identifier "x"')
    elif what == "update":
        if words == ["--help"]:
            print("--keep")
            return
        keep, app, installed = Path(words[1]), Path(words[2]), Path(words[3])
        if not keep.exists():
            shutil.copytree(app, keep)
        installed.rename(root / "between.app")
        keep.rename(installed)
        (root / "between.app").rename(keep)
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
    with tempfile.TemporaryDirectory(dir=scratch) as at:
        root = Path(at).resolve()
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
            (app / "Contents/Info.plist").write_text('<?xml version="1.0"?><plist version="1.0"><dict><key>CFBundleShortVersionString'
                                                     f"</key><string>{version}</string></dict></plist>")
        me = f"{sys.executable} -I {Path(__file__).resolve()} --way {root}"
        ways = [f"--way={name}={me} {what}" for name, what in (("quit-window", "quit"), ("stop-v1", "stop"), ("start-v1", "start"),
                ("open-app", "open"), ("codesign", "sign"), ("update-client", "update"))]
        begin = ["--v1", root / "v1", "--home", root / "home", "--client", root / "client", "--to", root / "v2", "--bin", root / "bin",
                 "--push-guard", root / "guard", "--app", root / "built/Nexus.app", "--installed", installed,
                 *[word for name in KNOWN for word in ("--accept", name)]]

        def switch(verb, *words, room=None):
            def full():
                resource.setrlimit(resource.RLIMIT_FSIZE, (room, room))
            r = subprocess.run([sys.executable, "-I", str(source / "tools/nexus-switch"), verb, "--work", str(root / "work"),
                                *(map(str, begin) if verb == "go" else ()), *(ways if verb != "lift" else ()), *map(str, words)],
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=300,
                               preexec_fn=full if room is not None else None)
            assert "Traceback" not in r.stdout, r.stdout
            return r.returncode, r.stdout

        def right(result, *words):
            assert result[0] == 0 and all(word in result[1] for word in words), f"exit {result[0]}\n{result[1]}"

        def stops(result, *words):
            assert result[0] == 1 and "STOPPED: " in result[1] and all(word in result[1] for word in words), f"exit {result[0]}\n{result[1]}"

        def held(path):
            fd = os.open(path, os.O_RDONLY)
            try:
                fcntl.flock(fd, fcntl.LOCK_SH | fcntl.LOCK_NB)
                return False
            except OSError:
                return True
            finally:
                os.close(fd)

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
            right(switch("lift"), "LIFTED: v2 took the word")
            right(switch("back"), "BACK on v1")
            back_on_v1()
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
            right(switch("back", "--stop-v2", "kill -9 " + pids), "BACK on v1")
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
            for program in (root / "work/bin").iterdir():   # there is nothing to copy of them, which would stop it with v1 up
                (root / "bin" / program.name).unlink()
                (root / "bin" / program.name).symlink_to(program)
            # Room for what is noted of the steps, and too little for v2's store.
            stops(switch("go", room=4 * (root / "work/state.json").stat().st_size), "v1's server: stop", "nexus-engine import exited",
                  "NO NEXUS RUNS NOW")
            right(switch("back"), "BACK on v1")
            back_on_v1()
            print("ok   back on a full disk, and back after a go that a full disk stopped with v1 ended", flush=True)

        every = {case.__name__: case for case in (there_and_back, left_over, hangs, lingers, no_app, lifted, late, full)}
        cases = [every[name] for name in names or every]
        way(root, "start", [])
        way(root, "open", [str(installed)])
        v1_up()
        was = picture()
        try:
            for case in cases:
                case()
        finally:
            for name in ("deaf", "lingers", "window.up", "server.up"):
                (root / name).unlink(missing_ok=True)
            out = subprocess.run(["ps", "-axo", "pid=,command="], stdout=subprocess.PIPE, text=True).stdout
            for line in out.splitlines():
                if str(root) in line and int(line.split()[0]) != os.getpid():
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
