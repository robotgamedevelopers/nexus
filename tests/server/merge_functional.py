"""/merge and /close all end to end (docs/merge.md): a real nexus-server process, its store on disk, the AIs' drivers
the fake harness (nexus_fake_driver, a script), and a window (merge_probe) linked as a window links. Each case runs in a
directory of its own, so the cases run side by side.

    merge_functional.py <nexus-server> <fake driver> <merge_probe> <socket temp dir> <case>

The cases:
    merge     three sessions, one at work mid-turn, one down holding another AI's message: the Merging bubble, the
              busy one stopped and archived at once (never waited for), the one summary pass as a turn of the fake
              harness, the opening in the new session, the held message given there after it, the sources archived,
              the name the AI gives lowercase
    closeall  /close all with a background job running in one session: the job ends with its session (stopped and
              archived at once, as a single /close archives), nothing on the AI's ledger, one fresh session stands
    restart   the server killed while the summary pass runs (the busy session stopped and archived before it), and
              started again: the merge completes, its pass run again once, its opening once
    failure   the summary pass ends in an error: the sessions come back and the failure is said
    clear     /clear in the merging session while its pass runs: the merge ends as /close all, the pass dropped, no
              opening, the held prompt dropped and said
    archived  the Merging tab archived mid-merge: the merge completes inside it, its opening going when it is loaded
"""

import json
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile
import time

HEX = "0123456789abcdef0123456789abcdef"


def state_format():
    text = (Path(__file__).resolve().parents[2] / "src" / "sync" / "formats.h").read_text(encoding="utf-8")
    found = re.search(r"constexpr std::uint32_t kStateFormat = (\d+);", text)
    assert found, "src/sync/formats.h states no kStateFormat"
    return found.group(1)


def read(path):
    return path.read_text(encoding="utf-8") if path.exists() else ""


def script(home):
    h = str(home)
    done = 'emit {"kind":"done","outcome":"ok"}'
    return "\n".join([
        'emit {"kind":"hello","protocol":1,"harness":"codex","features":["limit","native-bus"]}',
        'emit {"kind":"credential","billing":"subscription","plan":"fixture"}',
        "option cycle",
        "option echo-input",
        "prompt go-off-duty",
        f"record-send {h}/turns",
        'emit {"kind":"ledger","nonce":"' + HEX + '","action":"duty","state":"off"}',
        done,
        "prompt work-long",
        f"record-send {h}/turns",
        f"await-file {h}/release-work",
        'stream 0 "The long work is finished."',
        done,
        "prompt crash-after",
        f"record-send {h}/turns",
        'stream 0 "Stopping now."',
        done,
        "pause 200",
        "exit 1",
        "prompt send-mail",
        f"record-send {h}/turns",
        'emit {"kind":"bus-send","nonce":"' + HEX + '","to":"ada","subject":"a note","body":"hello from bea"}',
        done,
        "prompt start-job",
        f"record-send {h}/turns",
        f"job {h}/job.pid",
        'stream 0 "A job runs."',
        done,
        "prompt list-ledger",
        f"record-send {h}/turns",
        'emit {"kind":"ledger","nonce":"' + HEX + '","action":"list"}',
        done,
        "send",
        f"record-send {h}/turns",
        f"if-file {h}/hold-pass await-file {h}/release-pass",
        f'if-file {h}/fail-pass emit {{"kind":"error","cause":"the fixture fails this turn","fix":"none"}}',
        f'if-file {h}/fail-pass emit {{"kind":"done","outcome":"error"}}',
        f'unless-file {h}/fail-pass stream 0 "Merged summary: the release work is done."',
        f'unless-file {h}/fail-pass emit {{"kind":"bus-query","nonce":"{HEX}","action":"name Inky Notes"}}',
        f'unless-file {h}/fail-pass emit {{"kind":"ledger","nonce":"{HEX}","action":"duty","state":"on"}}',
        f"unless-file {h}/fail-pass {done}",
    ]) + "\n"


class Nexus:
    def __init__(self, root, binary, driver, probe):
        self.home = root
        self.binary, self.probe_path = binary, probe
        self.state = root / ".nexus/server"
        work = root / "work"
        for directory in (self.state, work):
            directory.mkdir(mode=0o700, parents=True)
        (self.state / "config").write_text("machine testbench\n")
        (root / "fake-driver").symlink_to(driver)
        (root / "script").write_text(script(root))
        (self.state / "drivers").write_text(
            f"driver codex {root}/fake-driver --script {root}/script\n"
            f"ai ada codex {work}\nai bea codex {work}\n")
        self.env = {"HOME": str(root), "PATH": os.defpath, "LC_ALL": "C", "GIT_CONFIG_NOSYSTEM": "1",
                    "NEXUS_SILENT": "1"}
        self.server = None
        self.probe = None

    def start(self):
        log = (self.home / "server-output").open("ab")
        self.server = subprocess.Popen([self.binary, "serve"], env=self.env, stdout=log, stderr=log)
        deadline = time.monotonic() + 15
        while True:
            if self.server.poll() is not None:
                raise AssertionError(f"nexus-server exited with {self.server.returncode}:\n" + read(self.home / "server-output"))
            try:
                connect = subprocess.check_output([self.binary, "new"], timeout=8, env={
                    **self.env, "NEXUS_STATE_FORMAT": state_format(), "NEXUS_ASK_RUNNING": "1"},
                    stderr=subprocess.DEVNULL)
                if b"CONNECT" in connect:
                    break
            except (subprocess.CalledProcessError, subprocess.TimeoutExpired):
                pass
            if time.monotonic() > deadline:
                raise AssertionError("the server never took a window:\n" + read(self.home / "server-output"))
            time.sleep(0.1)
        self.probe = subprocess.Popen([self.probe_path], env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                      text=True)
        self.probe.stdin.write(connect.decode() if connect.decode().endswith("\n") else connect.decode() + "\n")
        self.probe.stdin.flush()
        assert self.probe.stdout.readline().strip() == "ready", "the window did not link"

    def ask(self, line):
        self.probe.stdin.write(line + "\n")
        self.probe.stdin.flush()
        answer = self.probe.stdout.readline().strip()
        assert not answer.startswith("error"), f"{line}: {answer}"
        return answer

    def sessions(self, ai=None):
        found = json.loads(self.ask("state"))["sessions"]
        return [s for s in found if ai is None or s["ai"] == ai]

    def send(self, session, text):
        self.ask(f"send {session} " + text.replace("\n", "\\n"))
        self.ask("wait")

    def create(self, ai):
        before = {s["id"] for s in self.sessions()}
        self.ask(f"create {ai}")
        self.ask("wait")
        made = self.until(lambda: [s for s in self.sessions(ai) if s["id"] not in before], f"a new session of {ai}")
        return made[0]["id"]

    def until(self, check, what, seconds=20):
        deadline = time.monotonic() + seconds
        while True:
            if self.server.poll() is not None:
                raise AssertionError(f"nexus-server exited with {self.server.returncode} waiting for {what}:\n" +
                                     read(self.home / "server-output")[-4000:])
            got = check()
            if got:
                return got
            if time.monotonic() > deadline:
                raise AssertionError(f"timed out after {seconds} s waiting for {what}\nturns:\n" +
                                     read(self.home / "turns")[-3000:] + "\nstate:\n" + json.dumps(self.sessions())[-3000:]
                                     + "\nserver:\n" + read(self.home / "server-output")[-4000:])
            time.sleep(0.1)

    def archived(self, ai):
        out = subprocess.run([self.binary, "archived-page", ai], env=self.env, capture_output=True, timeout=10)
        return out.stdout

    def turns(self):
        return read(self.home / "turns")

    def idle(self, session):
        return self.until(lambda: any(s["id"] == session and s["activity"] == 0 for s in self.sessions()),
                          f"session {session} idle")

    def kill(self):
        if self.probe and self.probe.poll() is None:
            self.probe.kill()
            self.probe.wait()
        self.server.send_signal(signal.SIGKILL)
        self.server.wait()

    def stop(self):
        if self.probe and self.probe.poll() is None:
            try:
                self.ask("quit")
            except (AssertionError, BrokenPipeError):
                pass
            self.probe.wait(timeout=5)
        if self.server and self.server.poll() is None:
            subprocess.run([self.binary, "stop"], env=self.env, stdout=subprocess.DEVNULL, timeout=10)
            try:
                self.server.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.server.kill()
                self.server.wait()


def sources(n, ai):
    """The AI's open sessions but the summary pass's own."""
    return [s["id"] for s in n.sessions(ai) if s["name"] != "merge summary"]


def texts(session):
    return [e["t"] for e in session["entries"]]


def bubble(session, prefix):
    return any(e["c"] and e["t"].startswith(prefix) for e in session["entries"])


def merge_case(n):
    n.start()
    x, y, z = n.create("ada"), n.create("ada"), n.create("ada")
    b = n.create("bea")
    n.send(z, "hello")
    n.idle(z)
    n.send(x, "crash-after")
    n.until(lambda: any(s["id"] == x and s["activity"] == 2 for s in n.sessions()), "session x down")
    n.send(y, "go-off-duty")
    n.idle(y)
    n.send(b, "send-mail")
    n.until(lambda: any(e["k"] == "bus" for s in n.sessions() if s["id"] == x for e in s["entries"]),
            "bea's message held in session x")
    n.send(y, "work-long")
    n.until(lambda: "work-long" in n.turns(), "session y at work")
    (n.home / "hold-pass").touch()      # the pass waits until the test has seen the merge under way
    n.send(z, "/merge")
    made = n.until(lambda: [s for s in n.sessions("ada") if bubble(s, "Merging ")], "the Merging bubble")[0]
    assert made["name"] == "merged", made
    # Every one archived at once: the one at work stopped first, never waited for (Glenn, 2026-12-10: "Yes it should
    # stop."); its long work never finishes.
    n.until(lambda: sources(n, "ada") == [made["id"]], "x, y and z archived, y stopped")
    (n.home / "release-pass").touch()
    passes = n.until(lambda: re.findall(r"^\[nexus: /merge\] ", n.turns(), re.M), "the summary pass")
    assert len(passes) == 1
    opening = f"You are ada.{made['id']}. You have now merged into one session, from ada.{x}, ada.{y}, ada.{z}."
    n.until(lambda: opening in n.turns(), "the opening")
    turns = n.turns()
    assert "Merged summary: the release work is done." in turns.split(opening, 1)[1], "the opening lacks the summary"
    # The held message goes to the new session after the opening.
    n.until(lambda: "hello from bea" in n.turns().split(opening, 1)[1], "the held message, after the opening")
    open_ada = n.sessions("ada")
    assert [s["id"] for s in open_ada] == [made["id"]], open_ada
    archived = n.archived("ada").decode(errors="replace")
    n.until(lambda: next(s for s in n.sessions("ada") if s["id"] == made["id"])["name"] == "inky notes",
            "the name the AI gave, lowercase")
    assert turns.count("[nexus: /merge] ") == 1
    return archived


def closeall_case(n):
    n.start()
    x, y = n.create("ada"), n.create("ada")
    n.send(x, "start-job")
    n.idle(x)
    pid = int(n.until(lambda: read(n.home / "job.pid").strip(), "the job's pid"))

    def alive():
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return False
        return True

    try:
        time.sleep(2.5)     # the server's look at the driver's tree (kJobRefreshMs) sees the job
        n.send(y, "/close all")
        fresh = n.until(lambda: [s for s in n.sessions("ada") if bubble(s, "Closed all: ")], "the Closed all bubble")[0]
        n.until(lambda: [s["id"] for s in n.sessions("ada")] == [fresh["id"]], "only the fresh session open")
        assert fresh["name"] == "", fresh
        assert "[nexus: /merge]" not in n.turns() and "You are ada." not in n.turns()
        # Ended with its session (Glenn, 2026-12-10: "Make /close all do the same thing as /close."), never carried to
        # the ledger.
        n.until(lambda: not alive(), "the job ended with its session")
        n.send(fresh["id"], "list-ledger")
        time.sleep(1.0)
        assert f"sleep (pid {pid}" not in read(n.home / "server-output"), "the job was carried to the ledger"
    finally:
        try:
            os.killpg(pid, signal.SIGKILL)
        except ProcessLookupError:
            pass


def restart_case(n):
    n.start()
    x, y = n.create("ada"), n.create("ada")
    n.send(x, "hello")
    n.idle(x)
    n.send(y, "work-long")
    n.until(lambda: "work-long" in n.turns(), "session y at work")
    (n.home / "hold-pass").touch()
    n.send(x, "/merge")
    made = n.until(lambda: [s for s in n.sessions("ada") if bubble(s, "Merging ")], "the Merging bubble")[0]
    n.until(lambda: sources(n, "ada") == [made["id"]], "x archived, y stopped and archived")
    n.until(lambda: "[nexus: /merge] " in n.turns(), "the summary pass, held")
    n.kill()            # while the summary pass runs
    (n.home / "release-pass").touch()
    n.start()
    opening = f"You are ada.{made['id']}. You have now merged into one session, from ada.{x}, ada.{y}."
    n.until(lambda: opening in n.turns(), "the opening after the restart", seconds=30)
    time.sleep(1.5)     # anything more would have come by now
    turns = n.turns()
    assert turns.count("[nexus: /merge] ") == 2, turns      # the one the kill cut, and the one run again
    assert turns.count(opening) == 1, turns
    assert [s["id"] for s in n.sessions("ada")] == [made["id"]]


def failure_case(n):
    n.start()
    x, y = n.create("ada"), n.create("ada")
    n.send(x, "hello")
    n.idle(x)
    n.send(y, "hello")
    n.idle(y)
    (n.home / "fail-pass").touch()
    n.send(x, "/merge")
    made = n.until(lambda: [s for s in n.sessions("ada") if bubble(s, "Merging ")], "the Merging bubble")[0]
    said = n.until(lambda: [t for s in n.sessions("ada") if s["id"] == made["id"] for t in texts(s)
                            if t.startswith("The merge did not finish")], "the failure said")[0]
    assert f"ada.{x}" in said and f"ada.{y}" in said, said
    assert {x, y} <= {s["id"] for s in n.sessions("ada")}, "the sessions did not come back"
    assert "You are ada." not in n.turns()


def clear_case(n):
    n.start()
    x, y = n.create("ada"), n.create("ada")
    n.send(x, "hello")
    n.idle(x)
    n.send(y, "work-long")
    n.until(lambda: "work-long" in n.turns(), "session y at work")
    (n.home / "hold-pass").touch()
    n.send(x, "/merge")
    made = n.until(lambda: [s for s in n.sessions("ada") if bubble(s, "Merging ")], "the Merging bubble")[0]["id"]
    n.until(lambda: sources(n, "ada") == [made], "y stopped and archived at once")
    n.send(made, "a held prompt")
    n.send(made, "/clear")
    line = "/clear ended the merge as /close all: its sessions stay archived; 1 held prompt dropped."
    n.until(lambda: any(texts(s) == [line] for s in n.sessions("ada") if s["id"] == made), "the cleared session's line")
    (n.home / "release-pass").touch()
    time.sleep(1.0)
    assert "You are ada." not in n.turns() and "a held prompt" not in n.turns()


def archived_case(n):
    n.start()
    x, y = n.create("ada"), n.create("ada")
    n.send(x, "hello")
    n.idle(x)
    n.send(y, "work-long")
    n.until(lambda: "work-long" in n.turns(), "session y at work")
    (n.home / "hold-pass").touch()
    n.send(x, "/merge")
    made = n.until(lambda: [s for s in n.sessions("ada") if bubble(s, "Merging ")], "the Merging bubble")[0]["id"]
    n.ask(f"archive {made}")
    n.ask("wait")
    n.until(lambda: made not in {s["id"] for s in n.sessions("ada")}, "the Merging tab archived")
    n.until(lambda: "[nexus: /merge] " in n.turns(), "the summary pass, the tab archived")
    (n.home / "release-pass").touch()
    time.sleep(1.5)
    assert "You are ada." not in n.turns(), "the opening went into an archived session"
    assert [s["id"] for s in n.sessions("ada")] == [], "a source came back"
    n.ask(f"load {made}")
    n.ask("wait")
    opening = f"You are ada.{made}. You have now merged into one session, from ada.{x}, ada.{y}."
    n.until(lambda: opening in n.turns(), "the opening once the tab is loaded back")
    assert n.turns().count(opening) == 1


CASES = {"merge": merge_case, "closeall": closeall_case, "restart": restart_case, "failure": failure_case,
         "clear": clear_case, "archived": archived_case}


def main():
    binary, driver, probe, temp, case = sys.argv[1:6]
    os.makedirs(temp, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=f"merge-{case}-", dir=temp) as directory:
        n = Nexus(Path(directory), binary, driver, probe)
        try:
            CASES[case](n)
        finally:
            n.stop()
    print(f"merge_functional {case}: ok")


if __name__ == "__main__":
    main()
