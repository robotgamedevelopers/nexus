"""Nexus.app as macOS and a person open it: the bare PATH, twice at once, with words it does not know.

usage: nexus_app_launch_test.py <Nexus.app's program> <scratch directory>
Headless, on state directories of its own.
"""
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time

PROGRAM = sys.argv[1]
BARE = "/usr/bin:/bin:/usr/sbin:/sbin"


def servers(state):
    """The application servers that run on `state`: pid to command and environment (ps shows a person his own)."""
    out = subprocess.run(["/bin/ps", "-axEww", "-o", "pid=,command="], capture_output=True, text=True,
                         errors="replace", check=True).stdout
    found = {}
    for line in out.splitlines():
        pid, _, rest = line.strip().partition(" ")
        if "--app-server" in rest and f"--state-dir {state} " in rest + " ":
            found[int(pid)] = rest
    return found


def wait_for(what, seconds, ready):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        got = ready()
        if got:
            return got
        time.sleep(0.05)
    raise AssertionError(f"{what}: not within {seconds} s")


def main():
    failures = []

    def check(ok, what):
        print(("ok   " if ok else "FAIL ") + what, flush=True)
        if not ok:
            failures.append(what)

    with tempfile.TemporaryDirectory(dir=sys.argv[2]) as scratch:
        scratch = Path(scratch).resolve()
        home = scratch / "home"
        home.mkdir()
        env = {"HOME": str(home), "PATH": BARE, "TMPDIR": os.environ.get("TMPDIR", "/tmp"),
               "USER": os.environ.get("USER", "nobody")}

        def opened(*args, limit=20):
            """(exit status, what it said); a run still going at the limit is ended and has no status."""
            try:
                r = subprocess.run([PROGRAM, *args], env=env, capture_output=True, text=True, timeout=limit)
                return r.returncode, r.stdout + r.stderr
            except subprocess.TimeoutExpired:
                return None, "still running"

        # Words it does not know, as a login item's or a supervisor's: a message, no window and no server.
        never = scratch / "never"
        for words in (["window", str(never)], ["--headless", "--state-dir", str(never), "--stat-dir", "x"],
                      ["server", "supervise", "--launchd", "--dir", str(never)], ["--headless", "--state-dir"]):
            status, said = opened(*words, limit=10)
            check(status == 2 and "Nexus.app:" in said, f"{words[0]}...{words[-1]!r} is refused ({status}): {said[-200:]}")
        check(not never.exists() and not (home / ".nexus-v2").exists(), "a refused start makes no state directory")

        state = scratch / "state"
        first = subprocess.Popen([PROGRAM, "--headless", "--state-dir", str(state)], env=env,
                                 stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            server = wait_for("the first nexus's server", 20, lambda: servers(state))
            wait_for("its store", 20, lambda: (state / "store").is_dir())
            seen = next(iter(server.values())).split(" PATH=", 1)[-1].split(" ")[0]
            check(seen == f"{home}/.local/bin:/opt/homebrew/bin:/usr/local/bin:{BARE}",
                  f"opened with macOS's bare PATH, the server has the person's: {seen}")

            link = scratch / "same"
            link.symlink_to(state)
            for name in (state, link):
                status, said = opened("--headless", "--state-dir", str(name))
                check(status == 0 and "is open already" in said, f"a second open on {name.name} ends by itself "
                      f"({status}): {said[-200:]}")
            check(first.poll() is None and set(servers(state)) == set(server), "the first and its one server go on")
        finally:
            first.send_signal(signal.SIGTERM)
            try:
                first.wait(20)
            except subprocess.TimeoutExpired:
                first.kill()
                first.wait()
        check(first.returncode == 0, f"the first quits when asked ({first.returncode})")
        status, said = opened("--headless", "--once", "--state-dir", str(state), limit=30)
        check(status == 0, f"after it, nexus opens there again ({status}): {said[-300:]}")

    if failures:
        sys.exit(f"{len(failures)} failed")
    print("nexus_app_launch_test: passed")


if __name__ == "__main__":
    main()
