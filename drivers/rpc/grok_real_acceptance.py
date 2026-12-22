"""FUNCTIONAL acceptance test of Grok child workers on the REAL grok binary: real model calls, real sockets, real
processes. Not a unit test, and not in the unit suite (its name is not test_*, so no discovery finds it); ctest runs it
under the labels functional and grok_real only in a build configured with -DNEXUS_GROK_REAL=ON (tests/driver).

Why (2026-12-17): Johnny's nexus_child_batch workers did nothing for two days while every fixture test was green.
driver.Turn.run bound the batch's served_tools before project_enabled was set, so the set held no project_shell; each
worker's first project_shell call was refused, Grok cancelled the worker's turn, and the runner reported "finished"
(PR #2084). Only the real binary, the real driver and real workers show both halves:

  positive  the real rpc driver (python -m nexus_rpc.driver grok, the real grok binary, a project dir), whose parent
            Grok is asked to submit 8 tasks to nexus_child_batch and wait; each task says "use project_shell to write
            <id>.txt containing <id>". Passes only if all 8 files hold their id AND all 8 tasks are finished in the
            driver's own batch ledger. Catches the driver's binding (tonight's bug: every task refused or cancelled).
  negative  GrokBatchRunner with its real executor (_run_grok_worker_acp) on a real project_tools socket that serves
            project_shell, with served_tools omitting project_shell. All 8 must come back refused with "nexus refused"
            in the reason, never finished, and no file written. Catches the runner reading a cancelled worker turn as
            its result (tonight's second bug).

It runs on a COPY of a signed-in Grok account's login, in a temporary directory, and never writes into the account it
copies. It refuses to start (skip) when the copied access token expires within MARGIN_S, so the copy never refreshes
it: a refresh by the copy could rotate the refresh token the real account holds.

    python3 grok_real_acceptance.py [--binary PATH] [--account-home DIR] [--sandbox PATH] [--keep]

Defaults: the newest ~/.nexus/server/policy-runtime/bin/grok-*, ~/.nexus/server/harness/grok/grok-main, and the
newest ~/.nexus/server/builds/*/bin/nexus-sandbox (none: the driver runs --no-sandbox, the admin's unwalled shell).
Environment: NEXUS_GROK_BINARY, NEXUS_GROK_ACCOUNT_HOME, NEXUS_SANDBOX override them.

Exit: 0 passed, 1 failed, 77 skipped (no binary, no signed-in account, or a token too near its expiry), with one line
saying which. It is also the gate a Grok update can run against the new binary (--binary): see docs/harness-updates.md.
"""

import argparse
import contextlib
import datetime
import glob
import json
import os
import queue
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SKIP = 77
TASKS = 8
ACCOUNT = "acceptance"
MARGIN_S = 45 * 60
PHASE_S = 900                      # each phase's own limit, seconds; reported by name when reached
TERMINAL = {"finished", "refused", "cancelled"}
# What the account copy takes: its login and its settings, nothing of its sessions or history.
COPIED = (".grok/auth.json", ".grok/config.toml", ".grok/models_cache.json", ".grok/settings_cache.json")


def say(line):
    print(f"grok-real: {line}", flush=True)


def skip(why):
    say(f"SKIP: {why}")
    sys.exit(SKIP)


def newest(pattern):
    found = [p for p in glob.glob(os.path.expanduser(pattern)) if os.access(p, os.X_OK)]
    return max(found, key=os.path.getmtime) if found else None


def expiries(auth):
    """Each login's access-token expiry in auth.json (Grok 1.0.88: {<issuer>::<id>: {..., "expires_at": ISO}})."""
    out = []
    for entry in json.loads(auth.read_text()).values():
        if isinstance(entry, dict) and isinstance(entry.get("expires_at"), str):
            at = entry["expires_at"].replace("Z", "+00:00")
            out.append(datetime.datetime.fromisoformat(at).timestamp())
    return out


def refresh_tokens(auth):
    return sorted(e.get("refresh_token", "") for e in json.loads(auth.read_text()).values() if isinstance(e, dict))


def copy_account(source, root):
    """A private copy of the account's login under root's ~/.nexus/server/harness/grok/ACCOUNT."""
    home = root / ".nexus/server/harness/grok" / ACCOUNT
    (home / ".grok").mkdir(parents=True, mode=0o700)
    for name in (".nexus-enrolled", *COPIED):
        src = source / name
        if src.is_file():
            shutil.copyfile(src, home / name)
            os.chmod(home / name, 0o600)
    (home / "room").mkdir(mode=0o700)
    return home


def tasks(work, tag):
    ids = [f"{tag}{i}" for i in range(1, TASKS + 1)]
    return ids, [{"id": i, "prompt": (
        f"Use the project_shell tool to run exactly this one command: printf '%s' {i} > {work}/{i}.txt\n"
        f"It writes the file {i}.txt containing {i}. Run nothing else, then reply with the single word done.")}
        for i in ids]


def files_ok(work, ids):
    bad = []
    for i in ids:
        f = work / f"{i}.txt"
        got = f.read_text().strip() if f.is_file() else None
        if got != i:
            bad.append(f"{i}.txt: {'missing' if got is None else repr(got[:40])}")
    return bad


def table(rows):
    for t in rows:
        say(f"  {t['id']:<6} {t['state']:<9} {(t.get('reason') or t.get('result') or '')[:220]!r}")


# The positive phase: the real driver.

class Driver:
    def __init__(self, binary, root, work, sandbox, log):
        self.events = queue.Queue()
        context = tempfile.TemporaryFile()
        context.write(b"An automated acceptance test of nexus_child_batch. Follow the prompt exactly.")
        context.seek(0)
        mode = ["--limit", "cwd"] if sandbox else ["--no-sandbox"]
        self.p = subprocess.Popen(
            [sys.executable, "-m", "nexus_rpc.driver", "grok", "--binary", str(binary), "--account", ACCOUNT,
             "--cwd", str(work), *mode, "--startup-context-fd", str(context.fileno())],
            cwd=HERE, pass_fds=[context.fileno()], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log,
            text=True, env={**os.environ, "HOME": str(root)}, start_new_session=True)
        context.close()
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.p.stdout:
            try:
                self.events.put(json.loads(line))
            except ValueError:
                pass
        self.events.put(None)

    def send(self, kind, **fields):
        self.p.stdin.write(json.dumps({"kind": kind, **fields}) + "\n")
        self.p.stdin.flush()

    def next(self, deadline):
        try:
            return self.events.get(timeout=max(0.1, deadline - time.time()))
        except queue.Empty:
            return "timeout"

    def close(self):
        with contextlib.suppress(OSError):
            self.p.stdin.close()
        try:
            self.p.wait(timeout=30)
        except subprocess.TimeoutExpired:
            with contextlib.suppress(OSError):
                os.killpg(self.p.pid, 9)
            self.p.wait()


def ledger(home):
    rows = {}
    for f in (home / ".nexus-grok-batches").glob("*.json"):
        with contextlib.suppress(OSError, ValueError):
            for t in json.loads(f.read_text()).get("tasks", []):
                rows[t["id"]] = t
    return rows


def positive(binary, root, home, work, sandbox, log):
    ids, specs = tasks(work, "pa")
    prompt = (
        "This is an automated acceptance test of the nexus_child_batch tool. Do exactly this, and nothing else:\n"
        "1. Call the tool nexus_child_batch once with these arguments (the tasks array exactly as given):\n"
        + json.dumps({"action": "submit", "tasks": specs}) + "\n"
        "2. Then call nexus_child_batch with {\"action\": \"wait\", \"all\": true, \"timeoutSeconds\": 600}, again "
        "and again, until no task is queued, working or waiting.\n"
        "3. Reply with one line per task: its id and its state. Never run a command or write a file yourself.")
    d = Driver(binary, root, work, sandbox, log)
    deadline = time.time() + PHASE_S
    try:
        hello = d.next(deadline)
        if not isinstance(hello, dict) or hello.get("kind") != "hello":
            return False, f"the driver did not say hello: {hello!r}"
        d.send("server", features=[], **({"sandbox": str(sandbox)} if sandbox else {}))
        d.send("send", turn=1, prompt=prompt)
        said, done = [], None
        while done is None:
            e = d.next(deadline)
            if e == "timeout":
                return False, f"timed out: the turn did not end within its {PHASE_S} s limit"
            if e is None:
                return False, "the driver exited before the turn's done"
            if e.get("kind") == "text":
                said.append(e.get("delta", ""))
            elif e.get("kind") == "done":
                done = e
        say(f"positive: the parent's turn ended {done.get('outcome')}; it said: {''.join(said)[-400:]!r}")
        # The batch can outlive the parent's turn (a kept host): its ledger is the driver's own record of each task.
        while True:
            rows = ledger(home)
            if all(rows.get(i, {}).get("state") in TERMINAL for i in ids):
                break
            if time.time() > deadline:
                table([rows.get(i, {"id": i, "state": "absent"}) for i in ids])
                return False, f"timed out: not every task ended within the phase's {PHASE_S} s limit"
            time.sleep(2)
    finally:
        d.close()
    table([rows[i] for i in ids])
    unfinished = [i for i in ids if rows[i]["state"] != "finished"]
    bad = files_ok(work, ids)
    if unfinished or bad:
        return False, (f"{len(unfinished)} of {TASKS} tasks not finished ({', '.join(unfinished)}); "
                       f"files wrong: {bad or 'none'}")
    return True, f"all {TASKS} tasks finished and all {TASKS} files hold their id"


# The negative phase: the runner's real executor, served_tools without project_shell (run in a child process whose
# HOME is the test's root, as the driver's is).

async def negative_phase(binary, home, work, sandbox):
    import asyncio
    from types import SimpleNamespace
    from nexus_rpc import backends, grok_batch, project_tools as pt
    from nexus_rpc.account_runtime import mcp_spec

    ids, specs = tasks(work, "na")
    async with pt.project_tools(home, str(work), [], wall=sandbox, admin=sandbox is None) as (_room, socket):
        turn = SimpleNamespace(harness="grok", project_enabled=True, project_socket=socket)
        served = backends.served_methods(turn) - {"nexus_child_batch", pt.COMMAND}
        assert "project_shell" not in served and pt.COMMAND == "project_shell"
        runner = grok_batch.GrokBatchRunner(max_subagents=TASKS, sweep=None)
        runner.bind_context(binary=str(binary), home=home, cwd=str(work), project_socket=socket,
                            served_tools=set(served), mcp=mcp_spec(socket))
        answer = await runner.handle_tool({"action": "submit", "tasks": specs})
        if answer.get("isError"):
            return {"error": answer["content"][0]["text"]}
        deadline = time.time() + PHASE_S
        while any(runner.state.tasks[i].state not in TERMINAL for i in ids) and time.time() < deadline:
            await runner.handle_tool({"action": "wait", "all": True, "timeoutSeconds": 30})
        rows = [{"id": i, "state": runner.state.tasks[i].state, "reason": runner.state.tasks[i].reason,
                 "result": runner.state.tasks[i].result} for i in ids]
        await runner.stop("acceptance test over")
        return {"rows": rows, "served": sorted(served)}


def negative(binary, root, home, work, sandbox, log):
    out = subprocess.run(
        [sys.executable, str(Path(__file__).resolve()), "--phase-negative", str(binary), str(home), str(work),
         str(sandbox or "")],
        cwd=HERE, env={**os.environ, "HOME": str(root)}, stdout=subprocess.PIPE, stderr=log, text=True,
        timeout=PHASE_S + 120)
    try:
        got = json.loads(out.stdout.strip().splitlines()[-1])
    except (ValueError, IndexError):
        return False, f"the negative phase exited {out.returncode} with no result: {out.stdout[-400:]!r}"
    if "error" in got:
        return False, f"submit refused: {got['error']}"
    rows = got["rows"]
    say(f"negative: served_tools without project_shell: {', '.join(got['served'])}")
    table(rows)
    wrong = [r["id"] for r in rows if r["state"] != "refused" or "nexus refused" not in r["reason"]]
    written = [i for i in (r["id"] for r in rows) if (work / f"{i}.txt").exists()]
    if wrong or written:
        return False, (f"{len(wrong)} of {TASKS} tasks not refused with 'nexus refused' ({', '.join(wrong) or 'none'}); "
                       f"files written anyway: {written or 'none'}")
    return True, f"all {TASKS} tasks refused with 'nexus refused' in the reason, none finished, no file written"


def main():
    if len(sys.argv) == 6 and sys.argv[1] == "--phase-negative":
        import asyncio
        _, _, binary, home, work, sandbox = sys.argv
        print(json.dumps(asyncio.run(negative_phase(binary, Path(home), Path(work), sandbox or None))))
        return 0
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--binary", default=os.environ.get("NEXUS_GROK_BINARY"))
    ap.add_argument("--account-home", default=os.environ.get("NEXUS_GROK_ACCOUNT_HOME",
                                                             "~/.nexus/server/harness/grok/grok-main"))
    ap.add_argument("--sandbox", default=os.environ.get("NEXUS_SANDBOX"))
    ap.add_argument("--keep", action="store_true", help="keep the temporary directory (logs, sessions) for a look")
    ap.add_argument("--only", choices=("positive", "negative"))
    a = ap.parse_args()

    binary = a.binary or newest("~/.nexus/server/policy-runtime/bin/grok-*")
    if not binary or not os.access(binary, os.X_OK):
        skip(f"no grok binary (looked for {a.binary or '~/.nexus/server/policy-runtime/bin/grok-*'}; "
             "set NEXUS_GROK_BINARY or --binary)")
    source = Path(os.path.expanduser(a.account_home))
    auth = source / ".grok/auth.json"
    if not auth.is_file() or not (source / ".nexus-enrolled").is_file():
        skip(f"no signed-in grok account at {source} (no .grok/auth.json or .nexus-enrolled; "
             "set NEXUS_GROK_ACCOUNT_HOME or --account-home)")
    try:
        left = min(expiries(auth)) - time.time()
    except (OSError, ValueError, TypeError) as err:
        skip(f"the account's auth.json at {source} could not be read: {type(err).__name__}")
    if left < MARGIN_S:
        skip(f"the account's access token expires in {int(left // 60)} min, under the {MARGIN_S // 60} min margin: a "
             "copy that refreshed it could rotate the real account's refresh token; run again after the account "
             "renews it")
    sandbox = a.sandbox or newest("~/.nexus/server/builds/*/bin/nexus-sandbox")
    version = subprocess.run([binary, "--version"], capture_output=True, text=True, timeout=30).stdout.strip()
    say(f"binary {binary} ({version}); account copied from {source}; "
        f"{'wall ' + sandbox if sandbox else 'no wall (--no-sandbox)'}")

    root = Path(tempfile.mkdtemp(prefix="nexus-grok-real-", dir="/tmp")).resolve()
    work = root / "work"
    work.mkdir(mode=0o700)
    home = copy_account(source, root)
    before = refresh_tokens(home / ".grok/auth.json")
    results = []
    with open(root / "driver.log", "w") as log:
        for name, phase in (("positive", positive), ("negative", negative)):
            if a.only and a.only != name:
                continue
            started = time.time()
            ok, why = phase(binary, root, home, work, sandbox, log)
            say(f"{name}: {'PASS' if ok else 'FAIL'} in {time.time() - started:.0f} s: {why}")
            results.append(ok)
    if refresh_tokens(home / ".grok/auth.json") != before:
        say("WARNING: the copy's refresh token changed during the run: the real account's may now be stale; "
            f"check {source} signs in")
    if not all(results):
        say(f"driver log: {root / 'driver.log'} (kept)")
        a.keep = True
    if a.keep:
        say(f"kept {root}")
    else:
        shutil.rmtree(root, ignore_errors=True)
    say("PASSED" if all(results) else "FAILED")
    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
