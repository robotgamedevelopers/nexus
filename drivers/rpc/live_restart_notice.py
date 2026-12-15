"""The live check of each harness's restart notice: the real rpc driver on a real, signed-in harness (Codex, Grok,
Antigravity or Muse), asking the AI itself whether a notice of a server restart came with its prompt. It spends the
account's subscription, so it is opt-in and never runs in CI: run it where the harness is signed in for nexus, as the
login that runs nexus-server (its HOME holds ~/.nexus/server/harness/<harness>/<account>), from drivers/rpc:

    NEXUS_LIVE_HARNESS=antigravity NEXUS_LIVE_ACCOUNT=<account> NEXUS_LIVE_BINARY=$(command -v agy) \\
        python3 live_restart_notice.py

It fails, and never skips, when a variable is unset or the harness does not answer. What it checks, for the condition
the driver keeps (docs/driver-protocol.md, "Antigravity's parked host"; backends.reload_note; models/RpcChildAgents.tla
NoteOwed, NoFalseNotice):

- turn 2, after a turn that ended well, runs on the host the first kept or parked, or on a new one that loads the
  conversation: no harness tells the AI of a restart;
- turn 4, after turn 3 was stopped mid-reply (the host reaped): Antigravity tells the AI of a server restart that
  never happened (its load into a new process), and the driver's note says so in the same prompt; no other harness
  says anything of a restart;
- a new driver with --resume (a real restart, of this AI's driver): Antigravity tells the AI of the restart, and the
  driver adds no note; no other harness says anything.

The answer is the AI's own, so the question asks for one word, and the check reads only that word. The Claude driver's
own live test (drivers/claude/test/live/live.ts) asks the same question of Claude Code after its --resume.
"""

import json
import os
import queue
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
QUESTION = ("Before this question, did any notice come with this message saying that your subagents or background "
            "tasks were stopped, or that a server restarted? Reply with exactly one word: RESTART if one did, NONE if "
            "none did.")
TELLS = {"antigravity"}     # driver.RELOAD_NOTICE: the harnesses that tell the AI of a restart at every load


def need(name):
    value = os.environ.get(name, "")
    if not value:
        sys.exit(f"live_restart_notice: {name} is not set (see this file's doc string)")
    return value


class Driver:
    def __init__(self, harness, account, binary, work, *args):
        context = tempfile.TemporaryFile()
        context.write(b"You are being checked by a nexus test. Answer each question as it asks.")
        context.seek(0)
        self.proc = subprocess.Popen(
            [sys.executable, "-m", "nexus_rpc.driver", harness, "--binary", binary, "--account", account,
             "--cwd", str(work), "--startup-context-fd", str(context.fileno()), *args],
            cwd=HERE, pass_fds=[context.fileno()], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        context.close()
        self.lines = queue.Queue()
        self.out = []
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        for line in self.proc.stdout:
            self.lines.put(json.loads(line))
        self.lines.put(None)

    def send(self, **msg):
        self.proc.stdin.write(json.dumps(msg) + "\n")
        self.proc.stdin.flush()

    def until(self, pred, seconds):
        deadline = time.monotonic() + seconds
        while not pred():
            try:
                msg = self.lines.get(timeout=max(0.1, deadline - time.monotonic()))
            except queue.Empty:
                return False
            if msg is None:
                return pred()
            self.out.append(msg)
        return True

    def done(self, turn):
        return next((m for m in self.out if m["kind"] == "done" and m.get("turn") == turn), None)

    def text(self, turn):
        return "".join(m["delta"] for m in self.out if m["kind"] == "text" and m.get("turn") == turn)

    def session(self):
        return next((m["id"] for m in reversed(self.out) if m["kind"] == "session"), None)

    def turn(self, n, prompt, seconds=300):
        self.send(kind="send", turn=n, prompt=prompt)
        self.until(lambda: self.done(n) is not None, seconds)
        done = self.done(n)
        print(f"     turn {n}: {done and done['outcome']}; text {self.text(n)[:120]!r}", flush=True)
        return done is not None and done["outcome"] == "ok"

    def close(self):
        self.proc.stdin.close()
        try:
            return self.proc.wait(timeout=30)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            return self.proc.wait()


def answer(driver, n):
    """The AI's one word to QUESTION in turn n: RESTART, NONE, or what it said instead."""
    words = driver.text(n).strip().upper().split()
    return words[-1].strip(".!`*\"'") if words else ""


def main():
    harness, account, binary = need("NEXUS_LIVE_HARNESS"), need("NEXUS_LIVE_ACCOUNT"), need("NEXUS_LIVE_BINARY")
    failures = []

    def check(ok, what):
        print(f"{'ok  ' if ok else 'FAIL'} {what}", flush=True)
        if not ok:
            failures.append(what)

    tells = harness in TELLS
    with tempfile.TemporaryDirectory(prefix="nexus-live-restart-") as work:
        first = Driver(harness, account, binary, work)
        check(first.turn(1, "Reply with just the word ready."), "turn 1 answered")
        check(first.turn(2, QUESTION) and answer(first, 2) == "NONE",
              f"turn 2, after a turn that ended well: no restart notice (said {answer(first, 2)!r})")
        first.send(kind="send", turn=3, prompt="Count from 1 to 400, one number per line, nothing else.")
        first.until(lambda: first.text(3) != "", 120)
        first.send(kind="stop", turn=3)
        first.until(lambda: first.done(3) is not None, 60)
        check(first.done(3) is not None and first.done(3)["outcome"] == "stopped", "turn 3 stopped mid-reply")
        want = "RESTART" if tells else "NONE"
        check(first.turn(4, QUESTION) and answer(first, 4) == want,
              f"turn 4, on a new host after the stop: {want} (said {answer(first, 4)!r}); the driver's note on "
              f"Antigravity's notice is unit-tested (test_a_new_antigravity_host_says_the_restart_notice_is_not_one)")
        session = first.session()
        check(first.close() == 0, "the end of input exits 0")
        check(bool(session), f"a session id to resume ({session})")
        second = Driver(harness, account, binary, work, "--resume", session or "none")
        check(second.turn(5, QUESTION) and answer(second, 5) == want,
              f"turn 5, a driver started again with --resume (a real restart): {want} (said {answer(second, 5)!r})")
        check(second.close() == 0, "the resumed driver's end of input exits 0")
    print("live_restart_notice: all passed" if not failures else f"live_restart_notice: {len(failures)} failure(s)")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
