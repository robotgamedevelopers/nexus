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
    drawn     a Codex account, whose lookup is a made-up program: its card is in the idle session's window as soon as
              the lookup ends, never a turn of the server's loop later (up to a second, 2026-12-28)
"""

import hashlib
import json
import os
from pathlib import Path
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
        f"driver claude {n.home}/fake-driver --script {n.home}/script\nai ada claude {work}\n")
    config = n.state / "nexus-config"
    config.mkdir(mode=0o700)
    (config / "accounts.json").write_text(json.dumps({"version": 2, "accounts": [
        {"name": "acct", "provider": "claude", "email": EMAIL}]}))
    (config / "ais.json").write_text(json.dumps({"version": 2, "ais": [
        {"name": "ada", "accounts": ["acct"], "default": "acct"}]}))
    account = n.state / "accounts" / "acct"
    account.mkdir(mode=0o700, parents=True)
    (n.state / "accounts").chmod(0o700)
    private(account / "verified-claude.json", grant(1))
    if case == "renewed":
        key = hashlib.sha256(json.dumps(grant(1), sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        journal = account / ".verified-claude-renew"
        (journal / "config").mkdir(mode=0o700, parents=True)
        journal.chmod(0o700)
        private(journal / "source.json", {"version": 2, "sha256": key, "phase": "sending"})
        private(journal / "config" / ".credentials.json", "{}")
        private(account / ".verified-claude.write", grant(2))
    return account


def run(n, case):
    account = set_up(n, case)
    start(n)
    session = n.create("ada")
    before = [s for s in n.sessions("ada") if s["id"] == session][0]["entries"]
    log = lambda: read(n.home / "server-output")     # noqa: E731
    n.send(session, "/usage")
    n.until(lambda: "/usage: no usage percentage known, nothing shown" in log(), "the /usage's end")
    time.sleep(1.5)     # anything more would have come by now: the loop looks every 50 ms
    lookups = [line for line in log().splitlines() if "usage lookup" in line]
    assert len(lookups) == 1 and lookups[0].endswith(
        "account acct: usage lookup failed: exited with code 14 (the login's access token has ended)"), lookups
    renewals = [line for line in log().splitlines() if "acct: login renew" in line]
    assert len(renewals) == 1, renewals
    stored = json.loads((account / "verified-claude.json").read_text())["credential"]["accessToken"]
    if case == "refused":
        assert "acct: login renewal refused: the installed Claude CLI's OAuth settings" in renewals[0], renewals
        assert stored == "made-up-access-1", stored
    else:
        assert renewals[0].endswith("acct: login renewed"), renewals
        assert stored == "made-up-access-2", stored
    after = [s for s in n.sessions("ada") if s["id"] == session][0]["entries"]
    assert after == before, after
    assert not n.turns(), n.turns()
    assert "made-up" not in log()


def main():
    binary, driver, probe, temp, case = sys.argv[1:6]
    os.makedirs(temp, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=f"usage-{case}-", dir=temp) as directory:
        n = Nexus(Path(directory), binary, driver, probe)
        try:
            drawn(n) if case == "drawn" else run(n, case)
        finally:
            n.stop()
    print(f"usage_idle_functional {case}: ok")


if __name__ == "__main__":
    main()
