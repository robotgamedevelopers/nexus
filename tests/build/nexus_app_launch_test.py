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

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from ends_with_test import watch

PROGRAM = sys.argv[1]
BARE = "/usr/bin:/bin:/usr/sbin:/sbin"


def servers(state):
    """The application servers that run on `state`: pid to command and environment (ps shows a person his own). A program that
    one of them is starting has its command until it is that program: that is no server, and has a server for its parent."""
    out = subprocess.run(["/bin/ps", "-axEww", "-o", "pid=,ppid=,command="], capture_output=True, text=True,
                         errors="replace", check=True).stdout
    found = {}
    for line in out.splitlines():
        pid, parent, rest = (line.split(None, 2) + ["", ""])[:3]
        if "--app-server" in rest and f"--state-dir {state} " in rest + " ":
            found[int(pid)] = (int(parent), rest)
    return {pid: rest for pid, (parent, rest) in found.items() if parent not in found}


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
        _end = watch(scratch)
        home = scratch / "home"
        home.mkdir()
        env = {"HOME": str(home), "PATH": BARE, "TMPDIR": os.environ.get("TMPDIR", "/tmp"),
               "USER": os.environ.get("USER", "nobody"), "SHELL": "/bin/zsh"}
        # What a person's own shell startup gives, and prints.
        (home / "sdk/bin").mkdir(parents=True)
        (home / ".zprofile").write_text('echo "welcome back"\nexport PATH="$HOME/sdk/bin:$PATH"\n')

        def opened(*args, limit=20):
            """(exit status, what it said); a run still going at the limit is ended and has no status."""
            try:
                r = subprocess.run([PROGRAM, *args], env=env, capture_output=True, text=True, timeout=limit)
                return r.returncode, r.stdout + r.stderr
            except subprocess.TimeoutExpired:
                return None, "still running"

        # The build it says it is: the signature's hash, by which the installer and the person know it too.
        app = Path(PROGRAM).parents[2]
        shown = subprocess.run(["/usr/bin/codesign", "-dv", "--verbose=4", app], capture_output=True, text=True).stderr
        build = next(line[7:] for line in shown.splitlines() if line.startswith("CDHash="))
        said = subprocess.run([PROGRAM, "--headless", "--once", "--state-dir", str(scratch / "once")], env=env, capture_output=True,
                              text=True, timeout=60).stderr
        check(f"nexus-server: build {build}\n" in said, f"its server says that it is build {build}: "
              f"{[line for line in said.splitlines() if ': build' in line]}")
        source = (app / "Contents/Resources/drivers/source/NEXUS-SOURCE").read_text()
        check(source.startswith("commit ") and (app / "Contents/Resources/drivers/source/docs/rough-edges-fixed.txt").is_file(),
              f"the source it was made from is in it: {source.splitlines()[0]}")

        # Words it does not know, as a login item's or a supervisor's: a message, no window and no server.
        never = scratch / "never"
        for words in (["window", str(never)], ["--headless", "--state-dir", str(never), "--stat-dir", "x"],
                      ["server", "supervise", "--launchd", "--dir", str(never)], ["--headless", "--state-dir"]):
            status, said = opened(*words, limit=10)
            check(status == 2 and "Nexus.app:" in said, f"{words[0]}...{words[-1]!r} is refused ({status}): {said[-200:]}")
        # The same as launchd starts the login item: a start that is refused is not tried again and again.
        for words in (["window", str(never)], []):
            r = subprocess.run([PROGRAM, *words], env={**env, "XPC_SERVICE_NAME": "com.robotgamedevelopers.nexus-client"},
                               capture_output=True, text=True, timeout=10)
            check(r.returncode == 0 and "Nexus.app:" in r.stderr, f"started by launchd, {words or 'a copy'} is refused with 0 "
                  f"({r.returncode}): {r.stderr[-200:]}")
        check(not never.exists(), "a refused start makes no state directory")
        # A build, or a copy to try, opened as a double-click does: never on the person's own state.
        status, said = opened(limit=10)
        check(status == 2 and "not the installed one" in said, f"with no argument this build opens nothing ({status}): "
              f"{said[-200:]}")

        def nexus(state):
            return subprocess.Popen([PROGRAM, "--headless", "--state-dir", str(state)], env=env,
                                    stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)

        started = []
        state = scratch / "state"
        try:
            # Two at the same moment: one has it, the other is answered by it.
            started += [nexus(state), nexus(state)]
            wait_for("one of two to end", 60, lambda: [p for p in started if p.poll() is not None])
            gone = next(p for p in started if p.poll() is not None)
            first = started[1 - started.index(gone)]
            said = gone.stderr.read()
            check(gone.returncode == 0 and "started without a window" in said, f"of two at once one is told ({gone.returncode}): "
                  f"{said[-200:]}")
            server = wait_for("the one server", 60, lambda: servers(state))
            wait_for("its store", 60, lambda: (state / "store").is_dir())
            check((state / "client.sock").exists(), "it listens for a second open")
            seen = next(iter(server.values())).split(" PATH=", 1)[-1].split(" ")[0]
            wanted = [f"{home}/sdk/bin", f"{home}/.local/bin", "/opt/homebrew/bin", "/usr/local/bin", *BARE.split(":")]
            check(set(wanted) <= set(seen.split(":")) and seen.startswith(f"{home}/sdk/bin:"),
                  f"opened with macOS's bare PATH, the server has the person's shell's: {seen}")

            link = scratch / "same"
            link.symlink_to(state)
            for name in (state, link):
                status, said = opened("--headless", "--state-dir", str(name), limit=60)
                check(status == 0 and "started without a window" in said, f"a second open on {name.name} is answered and ends "
                      f"({status}): {said[-200:]}")
            check(first.poll() is None and set(servers(state)) == set(server), "the first and its one server go on")

            # Opened while the first quits: it waits, and is the one that runs.
            first.send_signal(signal.SIGTERM)
            started.append(nexus(state))
            first.wait(60)
            check(first.returncode == 0, f"the first quits when asked ({first.returncode})")
            next_server = wait_for("the server of the one opened meanwhile", 60,
                                   lambda: set(servers(state)) - set(server))
            check(started[-1].poll() is None and len(next_server) == 1, "nexus opened while another quits is there after it")

            # One that was killed leaves its socket and holds nothing. Its server ends by itself, a moment later: until it
            # has let the store go the new one's is started again, as after any failed start.
            started[-1].kill()
            started[-1].wait()
            started.append(nexus(state))

            def settled():
                before = set(servers(state))
                time.sleep(2)
                return before if len(before) == 1 and before == set(servers(state)) else None

            last = wait_for("one server that stays, after a crash", 60, settled)
            check(started[-1].poll() is None and not last & (set(server) | next_server),
                  "after a crash nexus opens there again, with a server of its own")
            # A startup file that never ends holds nothing up: nexus opens, with the places everybody has.
            (home / ".zprofile").write_text("sleep 600\n")
            other = scratch / "other"
            began = time.monotonic()
            started.append(nexus(other))
            server = wait_for("a server, though the shell hangs", 60, lambda: servers(other))
            seen = next(iter(server.values())).split(" PATH=", 1)[-1].split(" ")[0]
            check(seen == f"{home}/.local/bin:/opt/homebrew/bin:/usr/local/bin:{BARE}",
                  f"with a shell that hangs it has v1's three places ({time.monotonic() - began:.1f} s): {seen}")
            # As launchd starts it beside one that was opened by hand: it holds still, ends when that one is quit, and is there when
            # that one crashes.
            item = {**env, "XPC_SERVICE_NAME": "com.robotgamedevelopers.nexus-client"}
            both = scratch / "both"

            def behind():
                started.append(nexus(both))
                wait_for("the one opened by hand", 60, lambda: servers(both) and (both / "store").is_dir())
                started.append(subprocess.Popen([PROGRAM, "--headless", "--state-dir", str(both)], env=item,
                                                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True))
                time.sleep(3)
                check(started[-1].poll() is None and len(servers(both)) == 1, "the login item beside one opened by hand holds still")
                return started[-2:]
            first, job = behind()
            job.send_signal(signal.SIGTERM)
            check(job.wait(60) == 0 and first.poll() is None, f"the login item is asked to end as it holds still: it ends with 0 ({job.returncode})")
            started.append(subprocess.Popen([PROGRAM, "--headless", "--state-dir", str(both)], env=item,
                                            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True))
            job = started[-1]
            time.sleep(3)
            first.send_signal(signal.SIGTERM)
            check(first.wait(60) == 0 and job.wait(60) == 0 and not servers(both), "that one is quit: the login item ends too, and nothing runs")
            first, job = behind()
            before = set(servers(both))
            first.kill()
            first.wait()
            wait_for("the login item's own server", 60, lambda: set(servers(both)) - before)
            check(job.poll() is None, "that one crashed: the login item is nexus now")
            job.send_signal(signal.SIGTERM)
            check(job.wait(60) == 0, "and ends with 0 when it is asked")
            # Asked to end while it is only starting: an end like any other, for launchd opens one that a signal ended again.
            early = scratch / "early"
            started.append(nexus(early))
            wait_for("its claim", 30, lambda: (early / "client.sock").exists())
            started[-1].send_signal(signal.SIGTERM)
            started[-1].wait(60)
            check(started[-1].returncode == 0 and not (early / "store").exists(),
                  f"nexus asked to end as it starts ends in order ({started[-1].returncode})")
        finally:
            # Asked to quit, not killed: a killed one's server goes on for a moment, writing in what is removed below.
            for p in started:
                if p.poll() is None:
                    p.terminate()
            for p in started:
                try:
                    p.wait(60)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()
            wait_for("every server to end", 60, lambda: not any(servers(scratch / name) for name in ("state", "other", "both", "early")))

    if failures:
        sys.exit(f"{len(failures)} failed")
    print("nexus_app_launch_test: passed")


if __name__ == "__main__":
    main()
