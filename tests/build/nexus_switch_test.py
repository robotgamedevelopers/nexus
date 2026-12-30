"""tools/nexus-switch over a made-up v1, with v2's real import and server, and made-up apps and windows.

usage: nexus_switch_test.py <nexus-engine> <app_engine_import_accept> <source root> <scratch directory>
What stands in for the system's own (osascript, open, v1's nexus-server) is this file with --way: each "nexus" is a process that holds
the lock the real one holds.
"""
import fcntl
import hashlib
import os
from pathlib import Path
import plistlib
import shutil
import signal
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ends_with_test import watch


def hold(at, gone):
    """Holds a lock until the file `gone` is gone."""
    fd = os.open(at, os.O_RDONLY if os.path.isdir(at) else os.O_RDWR | os.O_CREAT, 0o600)
    fcntl.flock(fd, fcntl.LOCK_EX)
    while os.path.exists(gone):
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
    return subprocess.Popen(list(map(str, words)), stdin=subprocess.DEVNULL, stdout=open(root / "apart.log", "ab"), stderr=subprocess.STDOUT,
                            start_new_session=True)


def way(root, what):
    me = (sys.executable, "-I", __file__, "--hold")
    if what == "quit":
        (root / "window.up").unlink(missing_ok=True)
    elif what == "stop":
        (root / "server.up").unlink(missing_ok=True)
    elif what == "start":
        (root / "server.up").touch()
        apart(root, *me, root / "v1/store", root / "server.up")
    elif what == "open-v1":
        (root / "window.up").touch()
        apart(root, *me, root / "client", root / "window.up")
    elif what == "open-v2":
        v2 = apart(root, root / "bin/nexus-engine", "ssp-server", "--state-dir", root / "home/.nexus-v2", "--repo-root", (root / "source").resolve(),
                   "--port", "0", "--ready-file", root / "ready", "--max-ms", "300000")
        (root / "v2.pid").write_text(str(v2.pid))


def main(engine, accept, source, scratch):
    for tool in ("nexus-switch", "nexus-update", "nexus-update-client", "nexus-deploy-main"):  # run by their names on the day
        assert os.access(source / "tools" / tool, os.X_OK), f"tools/{tool} is not a program: its executable bit is gone"
    with tempfile.TemporaryDirectory(dir=scratch) as at:
        root = Path(at).resolve()
        _end = watch(root)
        os.environ["HOME"] = str(root / "home")
        for folder in ("bin", "home/Applications/nexus.app", "client", "apps", "built/Nexus.app/Contents", "guard/git-hooks"):
            (root / folder).mkdir(parents=True)
        for program in (engine, accept, source / "app/tests/engine_import_accept.py"):
            shutil.copy2(program, root / "bin")
        (root / "source").symlink_to(source.resolve())
        (root / "built/Nexus.app/Contents/Info.plist").write_bytes(plistlib.dumps({"CFBundleShortVersionString": "2.0.0"}))
        place = root / "apps/nexus.app"
        (root / "home/Applications/nexus.app/app").write_text("v1")
        subprocess.run([root / "bin/app_engine_import_accept", "fixture-live", root / "v1"], check=True, stdout=subprocess.DEVNULL)
        me = f"{sys.executable} -I {Path(__file__).resolve()} --way {root}"
        words = ["--v1", root / "v1", "--home", root / "home", "--client", root / "client", "--bin", root / "bin",
                 "--push-guard", root / "guard", "--app", root / "built/Nexus.app", "--place", place,
                 *[f"--way={name}={me} {what}" for name, what in (("quit-window", "quit"), ("stop-v1", "stop"), ("start-v1", "start"),
                                                                 ("open-v1", "open-v1"), ("open-v2", "open-v2"))]]

        def switch(verb, code, *said):
            r = subprocess.run([sys.executable, "-I", source / "tools/nexus-switch", verb, *map(str, words)], stdin=subprocess.DEVNULL,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=300)
            assert r.returncode == code and "Traceback" not in r.stdout and all(s in r.stdout for s in said), f"exit {r.returncode}\n{r.stdout}"
            return r.stdout

        def picture():
            """Every name of v1's directory and app, with what it is and when it was written."""
            return {str(p): (p.lstat().st_ino, p.lstat().st_mode, p.lstat().st_mtime_ns, hashlib.sha256(p.read_bytes()).hexdigest() if p.is_file() else "")
                    for top in (root / "v1", root / "home/Applications/nexus.app") for p in sorted([top, *top.rglob("*")])}

        def v1_is_up():
            wait(lambda: held(root / "v1/store") and held(root / "client"), "v1 is not up")
            assert picture() == was, "v1 changed"

        def v1_up():
            way(root, "start")
            way(root, "open-v1")
            v1_is_up()

        was = picture()
        v1_up()
        switch("look", 0, "nothing is in the way")
        words += ["--to", root / "home"]
        switch("go", 2, "unrecognized arguments: --to")     # it would be renamed, and v2's app opens no other
        del words[-2:]
        assert not (root / "home/.nexus-v2").exists()
        v1_is_up()
        print("ok   look changes nothing", flush=True)

        whole = (root / "v1/store/snapshot").read_bytes()
        stamp = (root / "v1/store/snapshot").stat()
        (root / "v1/store/snapshot").write_bytes(whole[:-1] + bytes([whole[-1] ^ 1]))
        assert "server: stop" not in switch("go", 1, "Nothing was changed") and held(root / "v1/store") and held(root / "client"), "v1 was ended"
        (root / "v1/store/snapshot").write_bytes(whole)
        os.utime(root / "v1/store/snapshot", ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
        v1_is_up()
        print("ok   a store that does not read whole is found with v1 up", flush=True)

        (place / "Contents").mkdir(parents=True)
        (place / "Contents/Info.plist").write_bytes(plistlib.dumps({"CFBundleShortVersionString": "1.0.80"}))
        switch("go", 1, "is version 1.0.80, not v2", "Nothing was changed")
        shutil.rmtree(place)
        v1_is_up()
        print("ok   an app that is not v2 is not written over", flush=True)

        # The import fails; then what came is not what v1 has; then v2 does not run.
        real = root / "engine"
        (root / "bin/nexus-engine").rename(real)
        for what, line, said in (("the import fails", 'case "$*" in *--look*) ;; "import --from"*"--client"*) echo no room >&2; exit 1;; esac', "no room"),
                                 ("not all came", 'case "$*" in *--look*) ;; "import --from"*"--client"*) "%s" "$@" || exit 1; rm -r "%s/home/.nexus-v2/harness"; exit;; esac'
                                  % (real, root), "v2 has not what v1 has"),
                                 ("v2 does not open", 'case "$1" in self-check) echo broken; exit 3;; esac', "v2 does not open: broken")):
            (root / "bin/nexus-engine").write_text(f'#!/bin/sh\n{line}\nexec "{real}" "$@"\n')
            (root / "bin/nexus-engine").chmod(0o700)
            switch("go", 1, "v1's server: stop", "STOPPED: ", said, "v1 runs again")
            assert not (root / "home/.nexus-v2/ais-may-start").exists()
            v1_is_up()
            print("ok   " + what + ": v1 runs again, as it was", flush=True)
        (root / "bin/nexus-engine").unlink()
        real.rename(root / "bin/nexus-engine")

        for again in (False, True):
            switch("go", 0, "lines equal", "each in its place", "v2 runs", *(["is kept"] if again else []))
            assert held(root / "home/.nexus-v2/store") and not held(root / "v1/store") and not held(root / "client")
            assert picture() == was, "v1 changed"
            assert (place / "Contents/Info.plist").read_bytes() == (root / "built/Nexus.app/Contents/Info.plist").read_bytes()
            wait(lambda: not (root / "home/.nexus-v2/ais-may-start").exists(), "v2 did not take the word that its AIs may start")
            switch("go", 1, "v2 runs: quit it first") if not again else None
            wait(lambda: held(root / "home/.nexus-v2/store"), "v2 was ended")
            os.kill(int((root / "v2.pid").read_text()), signal.SIGTERM)
            wait(lambda: not held(root / "home/.nexus-v2/store"), "v2 did not end")
            v1_up()     # and this is the whole way back
            print("ok   go" + (" again, into a new directory" if again else ", and v1 opened again after it"), flush=True)
    print("nexus_switch_test: passed")


if __name__ == "__main__":
    if sys.argv[1] == "--hold":
        hold(*sys.argv[2:4])
    elif sys.argv[1] == "--way":
        way(Path(sys.argv[2]), sys.argv[3])
    else:
        main(*map(Path, sys.argv[1:5]))
