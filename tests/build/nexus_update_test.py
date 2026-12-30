"""tools/nexus-update on the built Nexus.app, headless, with a state and an install directory of its own.

usage: nexus_update_test.py <Nexus.app> <source root> <scratch directory>
What is refused; an error once nexus has ended; an update; a build whose server does not start, and one that does not start at
all: each time the app from before is there again and runs; and the way back.
"""
import os
from pathlib import Path
import plistlib
import pwd
import shutil
import signal
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ends_with_test import watch

APP, ROOT = Path(sys.argv[1]), Path(sys.argv[2])
TOOL = ROOT / "tools/nexus-update"


def variant(place, version, spoil=None):
    subprocess.run(["/usr/bin/ditto", APP, place], check=True)
    info = place / "Contents/Info.plist"
    what = plistlib.loads(info.read_bytes())
    what["CFBundleShortVersionString"] = version
    info.write_bytes(plistlib.dumps(what))
    if spoil:
        spoil(place / "Contents")
    subprocess.run(["/usr/bin/codesign", "--force", "--sign", "-", "--identifier", what["CFBundleIdentifier"], "--timestamp=none",
                    place], check=True, capture_output=True)
    return place


def main():
    with tempfile.TemporaryDirectory(dir=sys.argv[3]) as scratch:
        scratch = Path(scratch).resolve()
        _end = watch(scratch)
        (scratch / "home").mkdir()
        (scratch / "tmp").mkdir()
        installed, state, kept = scratch / "apps/nexus.app", scratch / "state", scratch / "kept"
        installed.parent.mkdir()
        v1 = variant(scratch / "v1.app", "1.0.80")
        old, new = variant(scratch / "old.app", "2.0.1"), variant(scratch / "new.app", "2.0.2")

        def no_module(contents):
            shutil.copyfile("/usr/lib/libobjc.A.dylib" if os.path.exists("/usr/lib/libobjc.A.dylib") else "/bin/ls",
                            contents / "MacOS/application.dylib")
        server_fails = variant(scratch / "bad-server.app", "2.0.3", no_module)
        no_start = variant(scratch / "bad.app", "2.0.4", lambda c: shutil.rmtree(c / "Resources/scripts/sprint"))
        subprocess.run(["/usr/bin/ditto", old, installed], check=True)
        env = {"HOME": str(scratch / "home"), "USER": os.environ.get("USER", "nobody"), "PATH": "/usr/bin:/bin:/usr/sbin:/sbin",
               "TMPDIR": str(scratch / "tmp"), "NEXUS_TEST_OF_THE_CALLER": "x"}
        start = [str(installed / "Contents/MacOS/Nexus"), "--headless", "--state-dir", str(state)]
        ours = ["--installed", str(installed), "--state", str(state), "--dir", str(kept), "--after", "1", "--open-with", " ".join(start)]
        log = kept / "update.log"

        def version():
            return plistlib.loads((installed / "Contents/Info.plist").read_bytes())["CFBundleShortVersionString"]

        def running():
            out = subprocess.run(["/bin/ps", "-axww", "-o", "pid=,command="], capture_output=True, text=True, errors="replace").stdout
            return {int(line.split(None, 1)[0]) for line in out.splitlines() if str(state) in line and "/MacOS/Nexus" in line
                    and "nexus-update" not in line}

        def update(*words, ends):
            before = log.read_text().count("===") if log.exists() else 0
            r = subprocess.run([sys.executable, "-I", str(TOOL), *words, *ours], env=env, capture_output=True, text=True, timeout=60)
            assert r.returncode == 0 and "comes back by itself" in r.stdout, r
            return wait_for(ends, before)

        def wait_for(ends, before):
            until = time.monotonic() + 300
            while time.monotonic() < until:
                said = log.read_text() if log.exists() else ""
                last = said.rsplit("===", 1)[-1]
                if said.count("===") > before and any(end in last for end in ("UP: ", "WENT BACK", "NOT UPDATED", "NEXUS IS NOT UP", "STOPPED")):
                    assert ends in last, last
                    return last
                time.sleep(0.2)
            raise AssertionError("no end in the log: " + log.read_text())

        try:
            subprocess.Popen(start, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            until = time.monotonic() + 60
            while len(running()) != 3:
                assert time.monotonic() < until, "nexus did not start"
                time.sleep(0.1)

            def refused(why, *words, code=1):
                r = subprocess.run([sys.executable, "-I", str(TOOL), *words, *ours], env=env, capture_output=True, text=True, timeout=60)
                assert r.returncode == code and why in r.stderr, r
                assert running() == now, "nexus did not run on"

            now = running()
            refused("is version 1, not 2", "go", str(v1))
            (scratch / "link.app").symlink_to(new)
            refused("not there as an app of its own", "go", str(scratch / "link.app"))
            refused("no app from before", "back")
            r = subprocess.run([sys.executable, "-I", str(TOOL), "go", str(new), *ours, "--state", str(scratch / "none")], env=env,
                               capture_output=True, text=True)
            assert r.returncode == 1 and "no state of nexus v2" in r.stderr and running() == now, r
            print("ok   v1, a link, no state, and nothing to go back to are refused, and nexus runs on")

            # The apps cannot change places once nexus has ended; another update is asked for meanwhile.
            begun = subprocess.run([sys.executable, "-I", str(TOOL), "go", str(new), *ours, "--after", "6"], env=env, capture_output=True, text=True)
            assert begun.returncode == 0, begun
            refused("one of the two at a time may", "go", str(new))
            refused("one of the two at a time may", "go", str(new), "--dir", str(scratch / "other-dir"))
            installed.parent.chmod(0o500)
            try:
                wait_for("NOT UPDATED", 0)
            finally:
                installed.parent.chmod(0o700)
            assert version() == "2.0.1" and len(running()) == 3 and not running() & now
            print("ok   an error after nexus has ended: it is opened again as it was; and two updates at once are one")

            first = running()
            update("go", str(new), ends="UP: ")
            assert version() == "2.0.2" and len(running()) == 3 and not running() & first
            shown = subprocess.run(["/bin/ps", "-Eww", "-o", "command=", *[f"-p{pid}" for pid in running()]], capture_output=True, text=True).stdout
            login_home = pwd.getpwuid(os.getuid()).pw_dir
            assert (f"HOME={login_home}" in shown and f"HOME={scratch / 'home'}" not in shown
                    and f"TMPDIR={scratch / 'tmp'}" not in shown
                    and "NEXUS_TEST_OF_THE_CALLER" not in shown), "it has the caller's environment"
            print("ok   an update: the new app runs, nothing of the old one, and nothing of the caller's environment")
            now = running()
            refused("installed already", "go", str(new))
            for bad in (server_fails, no_start):
                update("go", str(bad), ends="WENT BACK")
                assert version() == "2.0.2" and len(running()) == 3, (version(), running())
                print(f"ok   {bad.name} does not come up, and the app from before runs again")
            update("back", ends="UP: ")
            assert version() == "2.0.1" and len(running()) == 3
            print("ok   the way back, past the builds that never were up")
            update("back", ends="UP: ")
            assert version() == "2.0.2" and len(running()) == 3
            print("ok   and forward again")
            # Its log cannot be written from the first word on: the update goes on all the same, and so does the way back.
            deaf = scratch / "deaf"
            deaf.mkdir()
            os.mkfifo(deaf / "update.log")
            for words, then in ((("go", str(old)), "2.0.1"), (("back",), "2.0.2")):
                now = running()
                ear = os.open(deaf / "update.log", os.O_RDONLY | os.O_NONBLOCK)
                r = subprocess.run([sys.executable, "-I", str(TOOL), *words, *ours, "--dir", str(deaf), "--after", "2"], env=env,
                                   capture_output=True, text=True)
                os.close(ear)
                assert r.returncode == 0, r
                until = time.monotonic() + 120
                while version() != then or len(running()) != 3 or running() & now:
                    assert time.monotonic() < until, (version(), running(), now)
                    time.sleep(0.2)
                time.sleep(12)      # until it has said that nexus is up
                assert version() == then and len(running()) == 3 and (deaf / "before.json").is_file(), (version(), running())
            print("ok   an update and the way back whose log cannot be written")
            assert all(p.exists() for p in (old, new, server_fails, no_start)), "a source was moved"
        finally:
            for pid in running():
                try:
                    os.kill(pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
            until = time.monotonic() + 60
            while running() and time.monotonic() < until:
                time.sleep(0.1)
    print("nexus_update_test: passed")


if __name__ == "__main__":
    main()
