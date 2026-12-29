"""What a test starts ends with the test, whatever ends the test: a failure, a time limit, a cancelled job, a kill.

A test whose programs go on by themselves (an app that is opened, a server) calls watch(root) with its scratch directory, a real
path of its own that nothing else has in its name. A process of its own then waits for the end of the test, which it sees by a pipe
that only the test holds, ends every process that names that directory, and removes it.

usage: ends_with_test.py --check <scratch directory>     its own test
"""
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time


def watch(root):
    ours, tests = os.pipe()     # neither goes to a program the test starts: Python's do not
    # Without the caller's environment, by which a CI runner finds what a job left, and apart from its session and its children.
    subprocess.run([sys.executable, "-I", str(Path(__file__).resolve()), "--watch", str(root)], stdin=ours, stdout=subprocess.DEVNULL,
                   stderr=subprocess.DEVNULL, env={"PATH": "/usr/bin:/bin"}, start_new_session=True, check=True)
    os.close(ours)
    return tests


def naming(root):
    """The processes that name something in this directory."""
    out = subprocess.run(["/bin/ps", "-axww", "-o", "pid=,command="], capture_output=True, text=True, errors="replace").stdout
    rows = [line.split(None, 1) for line in out.splitlines()]
    return [int(row[0]) for row in rows if len(row) == 2 and root + "/" in row[1] and int(row[0]) != os.getpid()]


def wait_and_end(root):
    if os.fork():
        return
    os.chdir("/")
    while os.read(0, 4096):
        pass
    # Again until nothing is there for a while: one of them may just be starting another.
    none, until = 0, time.monotonic() + 60
    while none < 4 and time.monotonic() < until:
        found = naming(root)
        none = 0 if found else none + 1
        for pid in found:
            try:
                os.kill(pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        time.sleep(0.25)
    shutil.rmtree(root, ignore_errors=True)


def check(scratch):
    """A test that is killed, with a program that has left it."""
    root = os.path.realpath(tempfile.mkdtemp(dir=scratch))
    lives = "import time; time.sleep(600)"
    test = ("import os, subprocess, sys, time; sys.path.insert(0, sys.argv[1]); import ends_with_test; end = ends_with_test.watch(sys.argv[2]); "
            f"subprocess.Popen([sys.executable, '-I', '-c', {lives!r}, sys.argv[2] + '/app'], start_new_session=True); print('up', flush=True); "
            "time.sleep(600)")
    p = subprocess.Popen([sys.executable, "-I", "-B", "-c", test, str(Path(__file__).resolve().parent), root], stdout=subprocess.PIPE, text=True)
    bystander = subprocess.Popen([sys.executable, "-I", "-c", lives, root + "-another/app"])
    try:
        assert p.stdout.readline() == "up\n"
        until = time.monotonic() + 30
        while not naming(root):
            assert time.monotonic() < until, "the program did not start"
            time.sleep(0.05)
        time.sleep(1)
        assert naming(root) and os.path.isdir(root), "it was ended while its test went on"
        p.kill()
        p.wait()
        while naming(root) or os.path.isdir(root):
            assert time.monotonic() < until + 60, f"left behind: {naming(root)}"
            time.sleep(0.1)
        assert bystander.poll() is None, "a process of another directory was ended"
    finally:
        bystander.kill()
        bystander.wait()
        p.kill()
        p.wait()
    print("ends_with_test: passed")


if __name__ == "__main__":
    {"--watch": wait_and_end, "--check": check}[sys.argv[1]](sys.argv[2])
