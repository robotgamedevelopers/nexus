"""The real rpc driver (drivers/rpc, harness codex) as an AI's driver of the server link_e2e swap_keeps_work starts, over
the offline Codex fake (drivers/rpc/fake_harness.py) playing Codex 0.167.2's own recording of a sub-agent that outlives
its turn (drivers/rpc/fixtures/codex-0.167.2-subagent-after-turn.json). Nothing reaches a provider or the network.

    swap_rpc_driver.py prepare <drivers/rpc> <state> <home>
        once, before the server starts: the account `sample` under <home> (the server's HOME) with its receipt, the
        fake harness <state>/codex, the startup context, and the recording cut in two: the turn's start and its
        sub-agent's spawn and a first reply, held until <state>/turn-go exists, then the turn's end; and the sub-agent's end, held until
        <state>/agent-go exists. Prints the sub-agent's path and result, one per line.

    swap_rpc_driver.py <drivers/rpc> <state> [<the server's arguments>...]
        the drivers file's program: appends `start <pid> <its own resolved path> <arguments>` to <state>/starts, copies
        every line the server writes to the driver to <state>/input as `<pid> <line>` (the driver's whole input), then
        runs the driver as drivers/rpc/test_driver.run_fixture runs it (only the harness's launch replaced).

It is staged in each build's bin/ by the test and named through <server dir>/current/bin/, so its resolved path says
which build a driver was started from."""

import json
import os
import sys
import threading
from pathlib import Path


def prepare(rpc, state, home):
    sys.path.insert(0, str(rpc))
    from nexus_rpc import account_runtime
    account = home / ".nexus/server/harness/codex/sample"
    account.mkdir(parents=True, mode=0o700, exist_ok=True)
    # Owner-only all the way down from <home>, as the driver requires of an account's path (account_runtime.home_for).
    for part in (".nexus", ".nexus/server", ".nexus/server/harness", ".nexus/server/harness/codex"):
        (home / part).chmod(0o700)
    account_runtime.store_receipt(account, "codex")
    fake = state / "codex"
    fake.write_text("#!" + sys.executable + "\n" + (rpc / "fake_harness.py").read_text())
    fake.chmod(0o700)
    (state / "context").write_text("Standing instructions from a synthetic home.")
    recorded = json.loads((rpc / "fixtures" / "codex-0.167.2-subagent-after-turn.json").read_text())
    messages = json.loads(json.dumps(recorded["messages"]).replace(recorded["session"], "provider-session"))
    first = next(i for i, (m, p) in enumerate(messages)
                 if m == "turn/completed" and p.get("threadId") == "provider-session")
    done = next(i for i in range(first, len(messages)) if messages[i][0] == "item/completed"
                and messages[i][1].get("item", {}).get("kind") == "completed")
    child = next(p for m, p in messages[first + 1:done] if m == "turn/completed")
    result, = [i["text"] for i in child["turn"]["items"] if i.get("type") == "agentMessage"]
    path, = {p["item"]["agentPath"] for _, p in messages if p.get("item", {}).get("type") == "subAgentActivity"}

    def script(part):
        return [{"method": m, "params": p} for m, p in part]
    (account / "any-prompt").touch()
    # The turn's first words, shown before the hold (the recording's own reply belongs to its turn, not the fake's).
    first_words = ("item/completed", {"threadId": "provider-session", "turnId": "t",
                                      "item": {"type": "agentMessage", "text": "bo-before-swap "}})
    (account / "turn-hold.json").write_text(json.dumps({"before": script(messages[:first] + [first_words]),
                                                        "await": str(state / "turn-go")}))
    (account / "after-turn.json").write_text(json.dumps(script(messages[first + 1:done + 1])))
    (account / "after-turn-await").write_text(str(state / "agent-go"))
    print(path)
    print(result)
    return 0


def tee(state):
    """The driver's standard input through a pipe of this process's own, each line also appended to <state>/input."""
    source = os.dup(0)
    r, w = os.pipe()
    os.dup2(r, 0)
    os.close(r)
    log = open(state / "input", "ab", buffering=0)
    pid = str(os.getpid()).encode()

    def copy():
        partial = b""
        while True:
            chunk = os.read(source, 65536)
            if not chunk:
                break
            partial += chunk
            *lines, partial = partial.split(b"\n")
            for line in lines:
                log.write(pid + b" " + line + b"\n")
            os.write(w, chunk)
        os.close(w)
    threading.Thread(target=copy, daemon=True).start()


def main():
    if sys.argv[1] == "prepare":
        return prepare(Path(sys.argv[2]), Path(sys.argv[3]), Path(sys.argv[4]))
    rpc, state, rest = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3:]
    with open(state / "starts", "a") as f:
        f.write(f"start {os.getpid()} {os.path.realpath(__file__)} {' '.join(rest)}\n")
    if "--check" not in rest:
        tee(state)
    context = os.open(state / "context", os.O_RDONLY)
    sys.path.insert(0, str(rpc))
    sys.argv = [sys.argv[0], "codex", "--binary", str(state / "codex"), "--account", "sample",
                "--startup-context-fd", str(context), *rest]
    from test_driver import run_fixture
    run_fixture()
    return 0


if __name__ == "__main__":
    sys.exit(main())
