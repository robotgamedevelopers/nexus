#!/usr/bin/env python3
"""TLC checks in long-lived JVMs, one a slot (tests/model/TlcServer.java says why).

  tlc_server.py start <dir> <slots> <tla2tools.jar> [<java>]
      start <slots> servers, each on <dir>/slot.<i>.sock with its log <dir>/slot.<i>.log, and return once each
      listens. With NEXUS_TLC_SERVER=<dir>, tests/model/tlc-run.cmake sends its light checks there. Start as many
      slots as ctest -j: a check holds its slot until it ends.
  tlc_server.py check <dir> <work dir> <cap seconds> <TLC argument>...
      one check on a free slot: TLC's output on stdout, TLC's exit code as this one's. Exit 200 with the reason on
      stderr when no slot can take it; tlc-run.cmake then runs the check in a JVM of its own and says so.
  tlc_server.py stop <dir>
      end the servers, and name each slot that ended before (a check past its cap ends its slot).
  tlc_server.py --selftest
"""
import fcntl
import os
import select
import signal
import socket
import subprocess
import sys

NO_SLOT = 200
EXIT_MARK = b"\0tlc-server-exit "
# A slot runs the flags tests/model/tlc-workers.cmake gives a check of two workers or fewer, the checks it is sent;
# opens RMI's object table to TlcServer.java, which unexports each check's fingerprint sets after it; and lets the
# collector clear soft references at once: a soft reference (RMI's per-class caches, by our reading; not traced) held
# every finished check's loader until the heap filled. Measured on one slot: with either of the two alone, 70 MB a
# check left after a full GC and 7.5 GB of RSS after 80 witnesses; with both, 149 MB of heap and 626 MB of RSS, flat
# from the 40th check.
FLAGS = ["-Xss16m", "-XX:+UseSerialGC", "-XX:TieredStopAtLevel=1", "-XX:SoftRefLRUPolicyMSPerMB=0",
         "--add-opens", "java.rmi/sun.rmi.transport=ALL-UNNAMED"]


def request(work, cap, args):
    return b"".join(s.encode() + b"\0" for s in [work, str(cap)] + list(args)) + b"\0"


def answer(data):
    """TLC's output and exit code from a server's answer; None for the code when the answer is cut short."""
    i = data.rfind(EXIT_MARK)
    if i < 0:
        return data, None
    try:
        return data[:i], int(data[i + len(EXIT_MARK):].strip())
    except ValueError:
        return data, None


def slot_count(dir):
    try:
        with open(os.path.join(dir, "slots")) as f:
            return int(f.read().strip())
    except (OSError, ValueError):
        return 0


def take(dir, n):
    """A slot's number and its lock, held for the check: the first free one, else (every slot busy, which a ctest -j
    no larger than the slot count never meets) the wait for one chosen by this process's id."""
    for i in range(n):
        f = open(os.path.join(dir, f"slot.{i}.lock"), "w")
        try:
            fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return i, f
        except BlockingIOError:
            f.close()
    i = os.getpid() % n
    f = open(os.path.join(dir, f"slot.{i}.lock"), "w")
    fcntl.flock(f, fcntl.LOCK_EX)
    return i, f


def check(dir, work, cap, args):
    n = slot_count(dir)
    if n < 1:
        print(f"tlc-server: {dir} has no slots (tlc_server.py start makes them)", file=sys.stderr)
        return NO_SLOT
    i, lock = take(dir, n)
    with lock:
        sock = os.path.join(dir, f"slot.{i}.sock")
        try:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.connect(sock)
        except OSError as e:
            print(f"tlc-server: slot {i} is gone ({e}); its log is {dir}/slot.{i}.log", file=sys.stderr)
            return NO_SLOT
        with s:
            s.sendall(request(os.path.abspath(work), cap, args))
            chunks = []
            while True:
                b = s.recv(65536)
                if not b:
                    break
                chunks.append(b)
    out, code = answer(b"".join(chunks))
    sys.stdout.buffer.write(out)
    sys.stdout.flush()
    if code is None:
        print(f"tlc-server: slot {i} ended during the check; its log is {dir}/slot.{i}.log", file=sys.stderr)
        return NO_SLOT
    return code


def start(dir, n, jar, java):
    os.makedirs(dir, exist_ok=True)
    server = os.path.join(os.path.dirname(os.path.abspath(__file__)), "TlcServer.java")
    procs = []
    for i in range(n):
        sock = os.path.join(dir, f"slot.{i}.sock")
        if os.path.exists(sock):
            os.unlink(sock)
        with open(os.path.join(dir, f"slot.{i}.log"), "w") as log:
            procs.append((i, sock, subprocess.Popen([java] + FLAGS + [server, sock, jar], stdout=log,
                                                    stderr=subprocess.STDOUT, start_new_session=True)))
    with open(os.path.join(dir, "pids"), "w") as f:
        f.write("".join(f"{p.pid}\n" for _, _, p in procs))
    for i, sock, p in procs:
        # A server listens once its socket exists; one that exits first did not start.
        while not os.path.exists(sock):
            if p.poll() is not None:
                print(f"tlc-server: slot {i} exited {p.returncode} at its start; its log is {dir}/slot.{i}.log",
                      file=sys.stderr)
                return 1
            select.select([], [], [], 0.05)
    with open(os.path.join(dir, "slots"), "w") as f:
        f.write(f"{n}\n")
    print(f"tlc-server: {n} slots in {dir}")
    return 0


def stop(dir):
    try:
        pids = [int(l) for l in open(os.path.join(dir, "pids")) if l.strip()]
    except OSError:
        print(f"tlc-server: {dir} has no servers to stop")
        return 0
    for i, pid in enumerate(pids):
        try:
            os.kill(pid, signal.SIGTERM)
        except ProcessLookupError:
            with open(os.path.join(dir, f"slot.{i}.log"), errors="replace") as log:
                tail = log.read()[-400:]
            print(f"tlc-server: slot {i} had ended before the stop; its log ends:\n{tail}")
    for f in ("slots", "pids"):
        if os.path.exists(os.path.join(dir, f)):
            os.unlink(os.path.join(dir, f))
    return 0


def selftest():
    cases = [
        ("request", request("/w", 60, ["-workers", "1", "M.tla"]), b"/w\x0060\x00-workers\x001\x00M.tla\x00\x00"),
        ("answer", answer(b"line\n\0tlc-server-exit 12\n"), (b"line\n", 12)),
        ("answer cut short", answer(b"line\npartial"), (b"line\npartial", None)),
        ("answer of no output", answer(b"\0tlc-server-exit 0\n"), (b"", 0)),
        ("answer with no code", answer(b"x\0tlc-server-exit zz\n"), (b"x\0tlc-server-exit zz\n", None)),
    ]
    bad = [f"{name}: got {got!r}, want {want!r}" for name, got, want in cases if got != want]
    for b in bad:
        print("tlc_server selftest:", b)
    print(f"tlc_server selftest: {len(cases) - len(bad)} of {len(cases)} as planted")
    return 1 if bad else 0


def main(argv):
    if argv[1:] == ["--selftest"]:
        return selftest()
    if len(argv) in (5, 6) and argv[1] == "start":
        return start(argv[2], int(argv[3]), argv[4], argv[5] if len(argv) == 6 else "java")
    if len(argv) >= 5 and argv[1] == "check":
        return check(argv[2], argv[3], int(argv[4]), argv[5:])
    if len(argv) == 3 and argv[1] == "stop":
        return stop(argv[2])
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
