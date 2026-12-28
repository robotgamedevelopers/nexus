"""/usage in an idle session whose Claude login's access token has ended, end to end (docs/accounts.md, the usage
card): a real nexus-server with its own verified Claude helper, a login of made-up values, no driver running, and a
window (merge_probe) linked as a window links; the server and window as tests/server/merge_functional.py runs them.

    usage_idle_functional.py <nexus-server> <fake driver> <merge_probe> <socket temp dir> <case>

Nothing here reaches the network. The cases:
    refused   the renewal cannot run (the made-up Claude CLI states no OAuth settings): one renewal, one line for the
              lookup, nothing drawn and nothing said in the session
    renewed   a renewal cut after its answer reached the disk is finished by this one, so the helper answers "renewed"
              with nothing sent; the grant it saves has ended too, so the lookup run once more ends without the
              network: one renewal, the second lookup's end, and no loop
    revoked, interrupted
              the journal says the login is dead, so the renewal answers that with nothing sent: the log's alone, and
              the account stays signed in, since no turn was refused
    joined    the same, but a driver starts while that renewal runs and is refused: it waits for its answer, and the
              account needs a sign-in
    drawn     a Codex account, whose lookup is a made-up program: its card is in the idle session's window as soon as
              the lookup ends, never a turn of the server's loop later (up to a second, 2026-12-28)
"""

import fcntl
import hashlib
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from merge_functional import Nexus, read  # noqa: E402

EMAIL = "ada@example.test"


def private(path, value):
    handle = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(handle, "w") as f:
        f.write(value if isinstance(value, str) else json.dumps(value))


def start(n):
    """The server, with the accounts and AIs written before it (hand edits are applied by a reload)."""
    n.start()
    done = subprocess.run([n.binary, "config", "reload"], env=n.env, capture_output=True, text=True, timeout=20)
    assert done.returncode == 0, done.stdout + done.stderr


def grant(n):
    return {"version": 1, "email": EMAIL, "obtainedAt": 1, "credential": {
        "accessToken": f"made-up-access-{n}", "refreshToken": f"made-up-refresh-{n}", "expiresAt": 1000 + n,
        "scopes": ["user:profile", "user:inference"]}}


CODEX = """#!/bin/sh
case " $* " in
*" nexus_rpc.usage "*) sleep 0.4; echo "9 -1 5 0 0"; date +%s.%N > "$HOME/ended-$8" ;;
*) exec "$HOME/fake-driver" --script "$HOME/script" ;;
esac
"""
TRIES = 3   # accounts: each is looked up at most once in five minutes


def drawn(n):
    python = n.home / "python"
    python.write_text(CODEX)
    python.chmod(0o700)
    work = n.home / "work"
    names = [f"cx{i}" for i in range(TRIES)]
    (n.state / "drivers").write_text(
        f"driver codex {python} -I -m nexus_rpc.driver --binary {n.home}/fake-driver\n" +
        "".join(f"ai ada{name} codex {work}\n" for name in names))
    config = n.state / "nexus-config"
    config.mkdir(mode=0o700)
    (config / "accounts.json").write_text(json.dumps({"version": 2, "accounts": [
        {"name": name, "provider": "codex"} for name in names]}))
    (config / "ais.json").write_text(json.dumps({"version": 2, "ais": [
        {"name": "ada" + name, "accounts": [name], "default": name} for name in names]}))
    for name in names:
        home = n.state / "harness" / "codex" / name
        home.mkdir(mode=0o700, parents=True)
        private(home / ".nexus-enrolled", "codex\n")
    for part in ("harness", "harness/codex"):
        (n.state / part).chmod(0o700)
    start(n)
    late = []
    for name in names:
        session = n.create("ada" + name)
        n.send(session, "/usage")
        ended = n.home / f"ended-{name}"
        deadline = time.monotonic() + 15
        while not any(e["t"] == "**Usage**\nUsage 9% used" for s in n.sessions() if s["id"] == session
                      for e in s["entries"]):
            assert time.monotonic() < deadline, "no card:\n" + read(n.home / "server-output")[-3000:]
            time.sleep(0.01)
        late.append(time.time() - float(read(ended)))
    assert not n.turns(), n.turns()
    print("the card after its lookup's end, s:", " ".join(f"{x:.3f}" for x in late), flush=True)
    # The loop looks every 50 ms while a lookup runs; the rest is the link. The least of the tries, so that a busy
    # host's own delay fails nothing.
    assert min(late) < 0.3, late


def set_up(n, case):
    work = n.home / "work"
    claude = n.home / "claude"
    claude.write_text("#!/bin/sh\nexit 1\n")
    claude.chmod(0o700)
    (n.state / "config").write_text(f"machine testbench\nclaude {claude}\n")
    (n.state / "drivers").write_text(
        f"driver claude {n.home}/fake-driver --script {n.home}/script --account from-the-file\n" +
        f"ai ada-acct claude {work}\n")
    config = n.state / "nexus-config"
    config.mkdir(mode=0o700)
    (config / "accounts.json").write_text(json.dumps({"version": 2, "accounts": [
        {"name": "acct", "provider": "claude", "email": EMAIL}]}))
    (config / "ais.json").write_text(json.dumps({"version": 2, "ais": [
        {"name": "ada-acct", "accounts": ["acct"], "default": "acct"}]}))
    (n.state / "accounts").mkdir(mode=0o700)
    account = n.state / "accounts" / "acct"
    account.mkdir(mode=0o700)
    store = grant(1)
    private(account / "verified-claude.json", store)
    if case == "refused":
        return
    key = hashlib.sha256(json.dumps(store, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
    journal = account / ".verified-claude-renew"
    (journal / "config").mkdir(mode=0o700, parents=True)
    journal.chmod(0o700)
    phase = {"renewed": "sending", "interrupted": "resending"}.get(case, "revoked")
    private(journal / "source.json", {"version": 2, "sha256": key, "phase": phase})
    private(journal / "config" / ".credentials.json", "{}")
    if case == "renewed":
        private(account / ".verified-claude.write", grant(2))


def signed_in(n, session):
    """Whether /info in `session` says its account is signed in."""
    n.send(session, "/info")
    said = n.until(lambda: [e["t"] for s in n.sessions() if s["id"] == session for e in s["entries"]
                            if e["t"].startswith("**Session info**")], "the /info")
    return "(signed in)" in said[-1]


def helper(operation):
    """Whether this test's helper runs `operation`: the account directory names it, and an ended one is a zombie."""
    listed = subprocess.run(["ps", "-axo", "stat=,args="], capture_output=True, text=True, timeout=10).stdout
    return any(f"nexus-claude-auth {operation} " in line and helper.accounts in line and not line.lstrip().startswith("Z")
               for line in listed.splitlines())


def joined(n):
    """The renewal for /usage waits for the account's lock, which the test holds, until a driver has been refused. The
    server is stopped while the lookup's helper ends, so the renewal cannot start before the test has the lock."""
    set_up(n, "revoked")
    (n.home / "script").write_text(
        f"count-starts {n.home}/starts\n"
        'emit {"kind":"hello","protocol":1,"harness":"fake","features":["limit"]}\n'
        'emit {"kind":"error","cause":"no token","fix":"make one","code":"no-credential"}\nexit 0\n')
    helper.accounts = str(n.state / "accounts")
    private(n.state / "accounts/acct/verified-claude.lock", "")
    start(n)
    session = n.create("ada-acct")
    with open(n.state / "accounts/acct/verified-claude.lock", "r+") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        n.send(session, "/usage")
        n.until(lambda: helper("usage"), "the lookup, waiting for the lock")
        n.server.send_signal(signal.SIGSTOP)
        try:
            fcntl.flock(lock, fcntl.LOCK_UN)
            n.until(lambda: not helper("usage"), "the lookup's helper to end")
            fcntl.flock(lock, fcntl.LOCK_EX)
        finally:
            n.server.send_signal(signal.SIGCONT)
        n.until(lambda: helper("renew"), "the renewal, waiting for the lock")
        n.send(session, "hello")
        n.until(lambda: read(n.home / "starts").strip(), "the driver's start")
        time.sleep(1)       # its refusal reaches the server
        assert helper("renew"), "the renewal did not wait"
    n.until(lambda: "account acct: usage lookup failed" in read(n.home / "server-output"), "the lookup's end")
    log = read(n.home / "server-output")
    assert log.count("Anthropic ended acct's login") == 1, log[-3000:]
    assert "acct: a driver's token was refused" not in log, "the refusal did not join the run"
    assert not signed_in(n, session), "a refused driver is held and nothing asks for a sign-in"


def run(n, case):
    set_up(n, case)
    account = n.state / "accounts" / "acct"
    start(n)
    session = n.create("ada-acct")
    before = [s for s in n.sessions("ada-acct") if s["id"] == session][0]["entries"]
    log = lambda: read(n.home / "server-output")     # noqa: E731
    n.send(session, "/usage")
    n.until(lambda: "/usage: no usage percentage known, nothing shown" in log(), "the /usage's end")
    time.sleep(1.5)     # anything more would have come by now: the loop looks every 50 ms
    lookups = [line for line in log().splitlines() if "usage lookup" in line]
    assert len(lookups) == 1 and lookups[0].endswith(
        "account acct: usage lookup failed: exited with code 14 (the login's access token has ended)"), lookups
    renewals = [line for line in log().splitlines() if "acct: login renew" in line or "Sign in to continue" in line]
    assert len(renewals) == 1, renewals
    stored = json.loads((account / "verified-claude.json").read_text())["credential"]["accessToken"]
    if case == "refused":
        assert "acct: login renewal refused: the installed Claude CLI's OAuth settings" in renewals[0], renewals
        assert stored == "made-up-access-1", stored
    elif case in ("revoked", "interrupted"):
        assert ("Anthropic ended acct's login" if case == "revoked" else "could not be confirmed") in renewals[0], renewals
        assert stored == "made-up-access-1", stored
    else:
        assert renewals[0].endswith("acct: login renewed"), renewals
        assert stored == "made-up-access-2", stored
    after = [s for s in n.sessions("ada-acct") if s["id"] == session][0]["entries"]
    assert after == before, after
    assert not n.turns(), n.turns()
    assert "made-up" not in log()
    assert signed_in(n, session), "/usage alone signed the account out"


def main():
    binary, driver, probe, temp, case = sys.argv[1:6]
    os.makedirs(temp, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=f"usage-{case}-", dir=temp) as directory:
        n = Nexus(Path(directory), binary, driver, probe)
        try:
            {"drawn": drawn, "joined": joined}.get(case, lambda n: run(n, case))(n)
        finally:
            n.stop()
    print(f"usage_idle_functional {case}: ok")


if __name__ == "__main__":
    main()
