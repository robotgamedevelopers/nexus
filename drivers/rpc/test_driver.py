import ast
import asyncio
import base64
import contextlib
import errno
import io
import json
import os
import signal
import stat
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from nexus_rpc import account_runtime, backends, driver, image_fit, reach


def alive(pid):
    """Whether process `pid` runs: a zombie, killed and waiting to be reaped, does not."""
    state = subprocess.run(["/bin/ps", "-o", "stat=", "-p", str(pid)], capture_output=True, text=True).stdout.strip()
    return bool(state) and not state.startswith("Z")

HERE = Path(__file__).resolve().parent
HARNESSES = ("codex", "antigravity", "grok", "muse")


def run_fixture():
    """Exercise the production bridge; substitute only the native executable launch policy."""
    import importlib
    from nexus_rpc.driver import main

    provider = importlib.import_module("nexus_rpc." + sys.argv[1] + "_account")

    def fake_command(binary, home, cwd, **kwargs):
        if sys.argv[1] == "codex":
            assert kwargs["limited"] == ("--limit" in sys.argv)
            if "--keep-out" in sys.argv:
                assert sys.argv[sys.argv.index("--keep-out") + 1] in kwargs["keep_out"]
        (home / "room").mkdir(mode=0o700, exist_ok=True)
        # Codex's own memories turned off (--no-memory), for a test to see.
        if kwargs.get("memory_off"):
            (home / "memory-off").touch()
        # The driver's tool socket, for a fake harness that calls the tools the driver serves.
        if kwargs.get("project_socket"):
            (home / "mcp-socket").write_text(str(kwargs["project_socket"]))
        return [binary]

    # A test of --check may shorten the harness's deadline, or have os.listdir refuse one folder of its root as macOS
    # privacy does (so that it holds as root too, whom chmod does not stop). The fake command stands in for the
    # macOS sandbox a start needs, so the check's sandbox test is the machine's own only when the test asks for it.
    from nexus_rpc import driver
    deadline = float(os.environ.get("NEXUS_TEST_CHECK_DEADLINE", driver.CHECK_DEADLINE))
    refused = os.environ.get("NEXUS_TEST_LISTDIR_EPERM")
    listdir = os.listdir

    def privacy(path="."):
        if refused and not isinstance(path, int) and os.fspath(path) == os.path.join(os.environ["HOME"], refused):
            raise PermissionError(errno.EPERM, os.strerror(errno.EPERM), os.fspath(path))
        return listdir(path)

    # A smoke test's reversed witness (test_harness_smoke) plants a pattern in nexus_sprint's schema: the one of
    # 2026-11-30 that Antigravity refused.
    planted = os.environ.get("NEXUS_TEST_PLANT_SPRINT_PATTERN")
    if planted:
        from nexus_rpc import sprint_tool
        sprint_tool.TOOL["inputSchema"]["properties"]["action"]["pattern"] = planted

    # The provider's sign-in host, as the test says it answers (reach.probe): no test reaches the network. Unset, it
    # answers; NEXUS_TEST_UNREACHABLE gives the cause it does not.
    from nexus_rpc import reach

    async def probe(host, port=443, timeout=3.0):
        return os.environ.get("NEXUS_TEST_UNREACHABLE") or None
    reach.probe = probe

    # Antigravity's Cloud Code, as the test says it answers: NEXUS_TEST_CLOUD_CODE_403 names a recorded 403 body
    # (fixtures/antigravity-validation-required.json's cloud_code_403), which every quota read answers. Unset, the
    # account has no token, so nothing is asked.
    answered = os.environ.get("NEXUS_TEST_CLOUD_CODE_403")
    if answered and sys.argv[1] == "antigravity":
        body = json.loads(Path(answered).read_text())["cloud_code_403"]

        def refused_quota(*args, **kwargs):
            raise provider.ValidationRequired(provider.validation_details(body))
        provider.read_oauth_token = lambda home, now=None: ("synthetic-access-token", False)
        provider.fetch_cloud_code_quota = refused_quota

    sandbox = getattr(provider, "NEEDS_SANDBOX", False) and "NEXUS_TEST_REAL_SANDBOX" in os.environ
    # The time now a reset said as a wait is read against (backends.now): a test's own, never the wall clock.
    from nexus_rpc import backends as clock
    fixed = os.environ.get("NEXUS_TEST_NOW")
    stamp = patch.object(clock, "now", lambda: float(fixed), create=True) if fixed else contextlib.nullcontext()
    # A prompt-only round trip uses no Git or SSH tools. Its synthetic Codex launch needs neither broker socket.
    prompt_only = os.environ.get("NEXUS_TEST_PROMPT_ONLY")
    grant = (patch("nexus_rpc.git_grant.GitGrant", return_value=contextlib.nullcontext())
             if prompt_only else contextlib.nullcontext())
    broker = patch.object(driver, "broker_binding", return_value=None) if prompt_only else contextlib.nullcontext()
    with patch.object(provider, "chat_command", fake_command), patch.object(driver, "CHECK_DEADLINE", deadline), \
            patch.object(provider, "NEEDS_SANDBOX", sandbox, create=True), patch.object(os, "listdir", privacy), \
            grant, broker, stamp:
        sys.exit(main())


class GrokQuota(unittest.TestCase):
    """backends.grok_quota: the window of Grok's `_x.ai/billing` config, read from the answer the driver already has."""

    class Turn:
        def __init__(self):
            self.windows = []

        def quota(self, minutes, percent):
            self.windows.append((minutes, percent))

    def read(self, billing):
        turn = self.Turn()
        backends.grok_quota(turn, billing)
        return turn.windows

    def test_period_names_the_window(self):
        week = {"start": "2026-11-30T00:00:00Z", "end": "2026-12-07T00:00:00Z"}
        month = {"start": "2026-11-01T00:00:00+00:00", "end": "2026-12-01T00:00:00+00:00"}
        february = {"start": 1769904000, "end": 1772323200}
        millis = {"start": 1764460800000, "end": 1765065600000}
        self.assertEqual(self.read({"config": {"creditUsagePercent": 37.4, "currentPeriod": week}}), [(10080, 37.4)])
        self.assertEqual(self.read({"config": {"creditUsagePercent": 5, "currentPeriod": month}}), [(43200, 5)])
        self.assertEqual(self.read({"config": {"creditUsagePercent": 100, "currentPeriod": february}}), [(43200, 100)])
        self.assertEqual(self.read({"config": {"creditUsagePercent": 0, "currentPeriod": millis}}), [(10080, 0)])

    def test_no_reading_is_no_window(self):
        week = {"start": "2026-11-30T00:00:00Z", "end": "2026-12-07T00:00:00Z"}
        for billing in ({}, {"config": {}}, {"config": None}, {"subscription_tier": "SuperGrok"},
                        {"config": {"currentPeriod": week}},
                        {"config": {"creditUsagePercent": "37", "currentPeriod": week}},
                        {"config": {"creditUsagePercent": True, "currentPeriod": week}},
                        {"config": {"creditUsagePercent": 37}},
                        {"config": {"creditUsagePercent": 37, "currentPeriod": {"start": "soon", "end": "later"}}},
                        {"config": {"creditUsagePercent": 37, "currentPeriod": {"start": week["end"], "end": week["start"]}}},
                        None):
            with self.subTest(billing=billing):
                self.assertEqual(self.read(billing), [])


class CleanExit(unittest.IsolatedAsyncioTestCase):
    """A harness whose turn ended well is asked to end (SIGTERM) before it is killed."""

    class Proc:
        def __init__(self, ends_on):
            self.pid = 4242
            self.returncode = None
            self.ends_on = ends_on
            self.ended = asyncio.Event()
            self.stdin = self
            self.signals = []

        def close(self):
            if self.ends_on == "eof":
                self.ended.set()

        async def communicate(self):
            await self.ended.wait()
            self.returncode = 0
            return b"", b""

        def killpg(self, pid, sig):
            assert pid == self.pid
            self.signals.append(sig)
            if sig == signal.SIGKILL or (sig == signal.SIGTERM and self.ends_on == "term"):
                self.ended.set()

    async def reap(self, ends_on, **kwargs):
        proc = self.Proc(ends_on)
        real = asyncio.timeout
        # No real time: every wait for the harness's own exit runs out at once.
        with patch("asyncio.timeout", lambda _: real(0)), patch("os.killpg", proc.killpg), \
                patch.object(driver, "end_tree", lambda *a, **k: None):
            await driver.reap(proc, None, **kwargs)
        return proc.signals

    async def test_well_ended_harness_is_asked_to_end_before_it_is_killed(self):
        self.assertEqual(await self.reap("term", stopped=False), [signal.SIGTERM])

    async def test_one_that_does_not_end_is_killed(self):
        self.assertEqual(await self.reap("never", stopped=False), [signal.SIGTERM, signal.SIGKILL])

    async def test_a_stopped_turn_is_killed_at_once(self):
        self.assertEqual(await self.reap("term", stopped=True), [signal.SIGKILL])


class ParkedHost(unittest.IsolatedAsyncioTestCase):
    """A parked host (driver.PARKS) is read between turns and ended the moment it does work of its own or closes, so
    nothing runs on it while the AI shows stopped (models/RpcChildAgents.tla Release, ParkedQuiet). No process, no
    real time: the host's reads are a script."""

    class Rpc:
        def __init__(self, script):
            self.script = list(script)

        async def event(self):
            if not self.script:
                raise driver.Failure("The harness closed its RPC stream.")
            return self.script.pop(0)

    async def idle(self, script):
        turn = driver.Turn.__new__(driver.Turn)
        rpc = self.Rpc(script)
        turn.parked, turn.host, turn.released, turn.rpc = True, (None, rpc), False, rpc

        async def release(stopped=False, why=None):
            turn.released = why     # what ended it, for the next host's note (backends.reload_note)
            turn.host = None
        turn.release = release
        return turn, await turn.idle()

    def update(self, kind, sid="provider-session"):
        return "session/update", {"sessionId": sid, "update": {"sessionUpdate": kind}}

    async def test_its_own_work_ends_it(self):
        for kind in ("agent_message_chunk", "agent_thought_chunk", "user_message_chunk", "tool_call",
                     "tool_call_update", "plan"):
            with self.subTest(kind=kind):
                quiet = [self.update("usage_update"), self.update("available_commands_update")]
                turn, prompt = await self.idle(quiet + [self.update(kind), self.update("usage_update")])
                self.assertIsNone(prompt)
                self.assertEqual(turn.released, driver.ENDED_OWN_WORK)
                # Read to the work and no further.
                self.assertEqual(len(turn.rpc.script), 1)

    async def test_it_ends_when_it_closes(self):
        turn, prompt = await self.idle([self.update("usage_update"), self.update("session_info_update")])
        self.assertIsNone(prompt)
        self.assertEqual(turn.released, driver.ENDED_EXITED)

    def test_what_is_not_work(self):
        for method, params in (self.update("usage_update"), self.update("current_mode_update"),
                               self.update("config_option_update"), ("_x.ai/billing", {}),
                               ("session/update", {"update": "text"})):
            self.assertFalse(backends.own_work(method, params), (method, params))
        self.assertEqual(driver.PARKS, {"antigravity"})
        self.assertIs(backends.PROMPTS["antigravity"], backends.acp_prompt)


class Protocol(unittest.TestCase):
    def test_quota_without_opening_a_thread(self):
        with tempfile.TemporaryDirectory() as folder:
            home = Path(folder)
            slot = home / ".nexus/server/harness/codex/sample"
            slot.mkdir(parents=True, mode=0o700)
            account_runtime.store_receipt(slot, "codex")
            fake = home / "codex"
            fake.write_text("#!" + sys.executable + "\n" + (HERE / "fake_harness.py").read_text())
            fake.chmod(0o700)
            reply = subprocess.run([sys.executable, "-m", "nexus_rpc.usage", "--binary", str(fake),
                                    "--account", "sample"], cwd=HERE, env={**os.environ, "HOME": str(home)},
                                   capture_output=True, text=True, timeout=15)
            # Weekly, no Fable window, five-hour, credits, and no reset time: no window is used up.
            self.assertEqual((reply.returncode, reply.stdout.strip()), (0, "-1 -1 37 1 0"))

    @contextlib.contextmanager
    def driver(self, harness, *args, rejected=False, receipt=True, root=None, name="sample", primary=False, context=None):
        directory = contextlib.nullcontext(root) if root else tempfile.TemporaryDirectory()
        with directory as root:
            account = Path(root) / ".nexus/server/harness" / harness / name
            account.mkdir(parents=True, mode=0o700, exist_ok=True)
            workspace = Path(root) / "workspace"
            workspace.mkdir(exist_ok=True)
            if receipt:
                account_runtime.store_receipt(account, harness)
            if rejected:
                (account / "signed-out").touch()
            fake = Path(root) / harness
            fake.write_text("#!" + sys.executable + "\n" + (HERE / "fake_harness.py").read_text())
            fake.chmod(0o700)
            with tempfile.TemporaryFile() as instructions:
                content = context or (b"Primary session context." if primary else b"Standing instructions from a synthetic home.")
                instructions.write(content)
                if primary:
                    (account / "primary-instructions").write_bytes(content)
                instructions.seek(0)
                cmd = [
                    sys.executable,
                    "-c",
                    "from test_driver import run_fixture; run_fixture()",
                    harness,
                    "--binary",
                    str(fake),
                    "--cwd",
                    str(workspace),
                    "--account",
                    name,
                    "--primary-context-fd" if primary else "--startup-context-fd",
                    str(instructions.fileno()),
                    *args,
                ]
                p = subprocess.Popen(
                    cmd,
                    cwd=HERE,
                    pass_fds=[instructions.fileno()],
                    stdin=-1,
                    stdout=-1,
                    stderr=-1,
                    text=True,
                    env={
                        **os.environ, "HOME": root,
                        **dict.fromkeys(("META_API_KEY", "OPENAI_API_KEY", "GEMINI_API_KEY", "XAI_API_KEY",
                                         "SSH_AUTH_SOCK", "OPENAI_BASE_URL", "NEXUS_TEST_SECRET",
                                         "NEXUS_SIGNIN_SOCKET", "ANTHROPIC_API_KEY", "GH_TOKEN", "GITHUB_TOKEN",
                                         "AWS_ACCESS_KEY_ID", "AWS_SECRET_ACCESS_KEY", "AWS_SESSION_TOKEN",
                                         "NOVA_SECRETS_PASSPHRASE", "DATABASE_PASSWORD", "NEXUS_SERVER_ONLY"),
                                       "synthetic-test-value"),
                    },
                )
                try:
                    hello = self.read(p)
                    self.assertEqual(hello["harness"], harness)
                    p.driver_features = hello["features"]
                    yield p, account
                finally:
                    p.stdin.close()
                    try:
                        p.wait(timeout=5)
                    finally:
                        if p.poll() is None:
                            p.kill()
                            p.wait()
                        p.stdout.close()
                        p.stderr.close()

    @staticmethod
    def read(p):
        return json.loads(p.stdout.readline())

    @staticmethod
    def send(p, kind, **fields):
        p.stdin.write(json.dumps({"kind": kind, **fields}) + "\n")
        p.stdin.flush()

    def reply(self, p, turn):
        """The turn's events to its done. A driver that names settled writes it just before every done: checked here,
        and left out of what is returned, so that a turn's last events read alike for every harness."""
        self.send(p, "send", turn=turn, prompt="Example?")
        events = []
        while not events or events[-1]["kind"] != "done":
            events.append(self.read(p))
        settled = [e for e in events if e["kind"] == "settled"]
        if "settled" in p.driver_features:
            self.assertEqual(settled, [events[-2]])
            self.assertEqual(settled[0]["turn"], turn)
            del events[-2]
        else:
            self.assertEqual(settled, [])
        return events

    def test_roundtrip(self):
        for h in HARNESSES:
            for args in ([], ["--resume", "missing"], ["--resume", "provider-session"]):
                with self.subTest(h=h, args=args), self.driver(h, *args) as (p, _):
                    for n in (10, 11):
                        events = self.reply(p, n)
                        self.assertEqual(events[-1]["outcome"], "ok", events)
                        if h in ("codex", "muse", "grok"):
                            minutes, percent = {"codex": (300, 37), "muse": (10080, 112), "grok": (10080, 37)}[h]
                            self.assertIn({"kind": "quota", "minutes": minutes, "used_percent": percent}, events)
                        else:
                            # Antigravity's ACP reports no quota (backends.acp): nothing is made up for it.
                            self.assertEqual([e for e in events if e["kind"] == "quota"], [])
                        self.assertEqual([e["delta"] for e in events if e["kind"] == "text"], ["Reply ✅"])
                        # A turn on a parked host (driver.PARKS) opens no session: the server holds the one it has.
                        self.assertEqual(
                            [e["id"] for e in events if e["kind"] == "session"],
                            [] if n == 11 and h in driver.PARKS else ["provider-session"]
                        )
                        self.assertEqual(
                            [e["code"] for e in events if e["kind"] == "error"],
                            ["session-not-found"] if n == 10 and "missing" in args else [],
                        )

    def test_new_driver_sessions_share_daily_discovery_and_observe_update(self):
        for harness in HARNESSES:
            with self.subTest(harness=harness), tempfile.TemporaryDirectory() as root:
                catalogs = Path(root) / "running-server" / "catalogs"
                deltas = []
                with patch.dict(os.environ, {"NEXUS_CATALOG_DIR": str(catalogs)}):
                    for epoch in ("", "", "updated"):
                        if epoch:
                            (catalogs / "refresh-generation").write_text(epoch)
                        with self.driver(harness, root=root) as (p, account):
                            if harness == "grok":
                                (account / "acp-config-options").touch()
                            methods = account / "methods.log"
                            before = len(methods.read_text().splitlines()) if methods.exists() else 0
                            self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
                            calls = methods.read_text().splitlines()[before:]
                            cache = catalogs / "accounts" / "sample" / (harness + ".json")
                            self.assertEqual(json.loads(cache.read_text())["generation"], epoch)
                            deltas.append((calls.count("model/list"), calls.count("session/set_config_option")))
                if harness in ("codex", "muse"):
                    self.assertEqual([count for count, _ in deltas], [1, 0, 1])
                else:
                    self.assertEqual([count for count, _ in deltas], [0, 0, 0])
                    first, fresh, update = (count for _, count in deltas)
                    self.assertEqual(first, update)
                    if harness == "antigravity":
                        self.assertLess(fresh, update)
                    else:
                        self.assertEqual(fresh, update)

    def test_startup_instructions_once_per_conversation(self):
        # Grok and Muse have no system prompt: the AI's standing instructions go with the first prompt of a
        # conversation the driver began, and never again, so a delivered bus message carries only itself (Johnny,
        # 2026-12-01: the whole startup text sat in front of every message, and the turn grew until it compacted).
        for h in ("grok", "muse"):
            for args, expected in (([], [True, False]), (["--resume", "missing"], [True, False]),
                                   (["--resume", "provider-session"], [False, False])):
                with self.subTest(h=h, args=args), self.driver(h, *args) as (p, account):
                    for n in (10, 11):
                        self.assertEqual(self.reply(p, n)[-1]["outcome"], "ok")
                    sent = [json.loads(line) for line in (account / "contexts.jsonl").read_text().splitlines()]
                    self.assertEqual([s["carried"] for s in sent], expected, sent)
                    self.assertEqual([s["began"] for s in sent], expected, sent)

    def test_every_harness_reports_what_it_spent(self):
        # Each harness's own token reports, in the shapes its fixtures record, reach the turn's done as one usage, the
        # cached input apart; a report for another turn or thread is not counted. The session's cost goes in only
        # where the harness gives a whole one (Muse's cumulative cost, an ACP usage_update's); none is made up.
        sid = "provider-session"
        codex = [{"method": "thread/tokenUsage/updated", "params": {"threadId": sid, "turnId": turn, "tokenUsage": {
                     "last": {"inputTokens": i, "cachedInputTokens": c, "cacheWriteInputTokens": 0,
                              "outputTokens": o, "reasoningOutputTokens": 0, "totalTokens": i + o}}}}
                 for turn, i, c, o in (("t", 10, 4, 5), ("t", 20, 0, 7), ("other", 99, 0, 99))]
        codex.append({"method": "thread/tokenUsage/updated", "params": {"threadId": "sub", "turnId": "t", "tokenUsage": {
            "last": {"inputTokens": 50, "cachedInputTokens": 0, "outputTokens": 50}}}})
        muse = [{"method": "session/tokenUsage", "params": {
                    "sessionId": sid, "turnId": turn, "promptTokens": p, "totalTokens": p + o,
                    "usage": {"inputTokens": p, "outputTokens": o, "cachedTokens": r, "cacheReadTokens": r,
                              "cacheWriteTokens": 0, "reasoningTokens": 0},
                    "cumulative": {"promptTokens": p, "outputTokens": o, "totalTokens": p + o, **cost}}}
                for turn, p, r, o, cost in (("t", 10, 3, 5, {"cost": {"usd": 0.25, "partial": True}}),
                                            ("t", 12, 0, 6, {"cost": {"usd": 0.5, "partial": False}}),
                                            ("old", 70, 0, 70, {}))]
        acp_cost = [{"method": "session/update", "params": {"sessionId": sid, "update": {
            "sessionUpdate": "usage_update", "used": 15, "size": 1000000, "cost": {"amount": 0.125, "currency": "USD"}}}}]
        cases = {
            "codex": ("codex-events.json", codex, None,
                      {"input_tokens": 26, "output_tokens": 12, "cache_read_tokens": 4, "cache_write_tokens": 0}, None),
            "muse": ("muse-events.json", muse, None,
                     {"input_tokens": 19, "output_tokens": 11, "cache_read_tokens": 3, "cache_write_tokens": 0}, 0.5),
            "antigravity": ("acp-events.json", acp_cost, {"usage": {
                "cachedReadTokens": 2, "cachedWriteTokens": 1, "inputTokens": 20, "outputTokens": 10,
                "thoughtTokens": 0, "totalTokens": 30}},
                {"input_tokens": 17, "output_tokens": 10, "cache_read_tokens": 2, "cache_write_tokens": 1}, 0.125),
            "grok": ("acp-events.json", [], {"_meta": {"inputTokens": 10, "outputTokens": 5, "usage": {
                "inputTokens": 20, "outputTokens": 10, "cachedReadTokens": 6, "cacheCreationTokens": 0,
                "totalTokens": 30, "modelCalls": 2}}},
                {"input_tokens": 14, "output_tokens": 10, "cache_read_tokens": 6, "cache_write_tokens": 0}, None),
        }
        for h, (name, script, result, usage, cost) in cases.items():
            with self.subTest(h=h), self.driver(h) as (p, home):
                (home / name).write_text(json.dumps(script))
                if result:
                    (home / "prompt-result.json").write_text(json.dumps(result))
                done = self.reply(p, 1)[-1]
                self.assertEqual(done["outcome"], "ok", done)
                self.assertEqual(done.get("usage"), usage)
                self.assertEqual(done.get("session_cost_usd"), cost)
                (home / name).unlink()
                (home / "prompt-result.json").unlink(missing_ok=True)
                # A turn the harness reports nothing for says nothing: the last turn's counts are not carried over.
                done = self.reply(p, 2)[-1]
                self.assertNotIn("usage", done)
                self.assertNotIn("session_cost_usd", done)

    def test_memory_is_the_same_directory_on_every_account(self):
        # Rowan, 2026-12-01: an AI woke with an empty memory after an account switch. The AI's one memory directory
        # (--memory-dir) reaches every harness on every account: what is written there on one is given on the next.
        for h in HARNESSES:
            with self.subTest(h=h), tempfile.TemporaryDirectory() as root:
                memory = Path(root) / ".nexus/server/ais/stella/memory"
                said = []
                for name in ("sample", "second"):
                    with self.driver(h, "--memory-dir", str(memory), root=root, name=name) as (p, account):
                        self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
                        said.append((account / "instructions.jsonl").read_text().splitlines()[0])
                    if name == "sample":
                        # Made at the first start, owner only, and the AI keeps its index there.
                        self.assertEqual(stat.S_IMODE(memory.stat().st_mode), 0o700)
                        (memory / "MEMORY.md").write_text("- [fleet](fleet.md) the fleet is mine to administer\n")
                first, second = map(json.loads, said)
                self.assertIn(f"Your memory is the directory {memory.resolve()}.", first)
                self.assertIn("It has no MEMORY.md yet.", first)
                self.assertIn("- [fleet](fleet.md) the fleet is mine to administer", second)
                # Codex's own tools reach it; the others' only through the project shell, which an AI not limited
                # has none of, so it is told that it has the index alone.
                self.assertEqual("Read and write it by its full path" in second, h == "codex")

    def test_no_memory_loads_nothing_makes_nothing_and_turns_the_harness_own_off(self):
        # ais.json's "memory": false (Glenn, 2026-12-01, for Patrick): no directory made, no index in the startup
        # text, and the harness's own memory off where it has a switch (Codex's memories, Grok's GROK_MEMORY=0).
        for h in HARNESSES:
            with self.subTest(h=h), tempfile.TemporaryDirectory() as root:
                with self.driver(h, "--no-memory", root=root) as (p, account):
                    self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
                    said = json.loads((account / "instructions.jsonl").read_text().splitlines()[0])
                    self.assertNotIn("memory is the directory", said)
                    self.assertNotIn("MEMORY.md", said)
                    self.assertEqual((account / "memory-off").exists(), h == "codex")
                    self.assertEqual((account / "grok-memory").read_text() if h == "grok" else None,
                                     "0" if h == "grok" else None)
                self.assertFalse(Path(root, ".nexus/server/ais").exists())
        # Both at once is the server's mistake, refused in one line, never one of them quietly.
        with tempfile.TemporaryDirectory() as root:
            memory = Path(root) / ".nexus/server/ais/stella/memory"
            for h in HARNESSES:
                with self.subTest(h=h, pair=True), \
                        self.driver(h, "--no-memory", "--memory-dir", str(memory), root=root) as (p, account):
                    error = self.read(p)
                    self.assertEqual(error["code"], "other")
                    self.assertIn("--no-memory", error["cause"])
                    self.assertIn("memory directory", error["cause"])
                    self.assertEqual(p.wait(timeout=3), 1)
                    self.assertFalse((account / "sent").exists())
            self.assertFalse(memory.exists())

    def test_codex_account_budget_reaches_the_native_harness(self):
        with self.driver("codex", "--account-capacity", "32") as (p, home):
            self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
            recorded = json.loads((home / "subagent-limit.json").read_text())
            self.assertEqual(recorded["args"], ["-c", "agents.max_concurrent_threads_per_session=31"])
            self.assertTrue((home.parents[2] / "account-capacity" / home.name).is_dir())

    def test_the_sub_agent_limit_reaches_each_harness(self):
        # ais.json's max_subagents: the server's --max-subagents reaches every harness by its own setting, as
        # tests/driver/subagent_limit_cases.json says, read from what the harness was started with (fake_harness: its
        # command line and its environment); 1024 with no flag (clamped to 64 total slots on Muse); nothing for
        # Antigravity, which has no setting. Out of range is refused before any harness runs.
        corpus = json.loads((HERE.parents[1] / "tests/driver/subagent_limit_cases.json").read_text())
        default, cases = corpus["default"], corpus["cases"]
        for case in cases:
            if case["harness"] not in HARNESSES:
                continue
            for args in ((["--max-subagents", str(case["max_subagents"])],) +
                         (((),) if case["max_subagents"] == default else ())):
                with self.subTest(case=case["name"], args=args), self.driver(case["harness"], *args) as (p, account):
                    self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
                    said = json.loads((account / "subagent-limit.json").read_text())
                    self.assertEqual(said, {"args": case["args"], "env": case["env"]})
        for h in HARNESSES:
            for bad in ("0", "1025", "x", "2.5"):
                with self.subTest(h=h, bad=bad), self.driver(h, "--max-subagents", bad) as (p, account):
                    error = self.read(p)
                    self.assertEqual(error["code"], "other")
                    # Refused as every malformed argument is: in one line, before any harness starts.
                    self.assertIn("Invalid startup arguments", error["cause"])
                    self.assertEqual(p.wait(timeout=3), 1)
                    self.assertFalse((account / "subagent-limit.json").exists())

    def test_a_walled_ai_is_not_started_in_a_directory_or_memory_that_is_a_link(self):
        # Each directory the wall grants to write is the directory itself at every start (wall_dirs.root_refusal): the
        # AI's own directory or its memory directory, moved away with a link left at its name, refuses the start
        # before any harness runs, naming the directory and the reason; it is never resolved and granted.
        for h in HARNESSES:
            with self.subTest(h=h, what="cwd"), tempfile.TemporaryDirectory() as root:
                root = os.path.realpath(root)
                person = Path(root, "person")
                person.mkdir()
                Path(root, "workspace").symlink_to(person)
                with self.driver(h, root=root) as (p, account):
                    error = self.read_or_fail(p, f"{h}: no refusal for a directory that is a link", guard=20)
                    self.assertEqual(error["code"], "other")
                    self.assertEqual(error["cause"], f"The AI's directory {root}/workspace is a symbolic link (to {person}): the wall "
                                     "grants a directory only as itself, owned by the person nexus runs as, and never what a link "
                                     "names.")
                    self.assertIn('"dir" in ais.json', error["fix"])
                    self.assertEqual(p.wait(timeout=3), 1)
                    self.assertFalse((account / "sent").exists())
                self.assertEqual(os.listdir(person), [], "nothing was made where the link leads")
            with self.subTest(h=h, what="memory"), tempfile.TemporaryDirectory() as root:
                root = os.path.realpath(root)
                person, memory = Path(root, "person"), Path(root, "kept", "memory")
                person.mkdir()
                memory.parent.mkdir()
                memory.symlink_to(person)
                with self.driver(h, "--memory-dir", str(memory), root=root) as (p, account):
                    error = self.read_or_fail(p, f"{h}: no refusal for a memory directory that is a link", guard=20)
                    self.assertEqual(error["code"], "other")
                    self.assertEqual(error["cause"], f"The AI's memory directory {memory} is a symbolic link (to {person}): the wall "
                                     "grants a directory only as itself, owned by the person nexus runs as, and never what a link "
                                     "names.")
                    self.assertIn('"memory" in ais.json', error["fix"])
                    self.assertEqual(p.wait(timeout=3), 1)
                    self.assertFalse((account / "sent").exists())

    def test_memory_directory_refusals(self):
        with tempfile.TemporaryDirectory() as root:
            for h in ("codex", "grok"):
                for extra in (["--memory-dir", root], ["--memory-dir", root + "/.ssh"],
                              ["--memory-dir", root + "/kept/memory"],
                              ["--memory-dir", root + "/.nexus/server/harness"]):
                    with self.subTest(h=h, extra=extra), self.driver(h, *extra, root=root) as (p, account):
                        error = self.read(p)
                        self.assertEqual(error["code"], "other")
                        self.assertIn("memory directory", error["cause"])
                        self.assertEqual(p.wait(timeout=3), 1)
                        self.assertFalse((account / "sent").exists())
            self.assertFalse(Path(root, "kept").exists())

    def test_primary_conversation_and_driver_restart(self):
        for harness in HARNESSES:
            with self.subTest(harness=harness), tempfile.TemporaryDirectory() as home:
                with self.driver(harness, root=home, primary=True) as (p, _):
                    events = self.reply(p, 1)
                    self.assertEqual(events[-1]["outcome"], "ok", events)
                    sid, = [e["id"] for e in events if e["kind"] == "session"]
                with self.driver(harness, "--resume", sid, root=home, primary=True) as (p, _):
                    events = self.reply(p, 2)
                    self.assertEqual(events[-1]["outcome"], "ok", events)
                    self.assertFalse(any(e["kind"] == "error" for e in events))
                    self.assertEqual([e["id"] for e in events if e["kind"] == "session"], [sid])

    def test_antigravity_conversation_keeps_its_room(self):
        # Antigravity resumes a conversation in the room it began in, and lists the nexus-worker sub-agent type only
        # from that room's agents: every turn of the conversation, in this driver and in one started after it, runs in
        # the room of its first turn, which still holds the agents.
        with tempfile.TemporaryDirectory() as root:
            for args, turns in (((), (1, 2)), (("--resume", "provider-session"), (1,))):
                with self.driver("antigravity", *args, root=root) as (p, account):
                    self.send(p, "server", features=["native-bus"])
                    for n in turns:
                        events = self.reply(p, n)
                        self.assertEqual(events[-1]["outcome"], "ok", events)
            rooms = [json.loads(line) for line in (account / "rooms.jsonl").read_text().splitlines()]
            # The first driver's second turn runs on its parked host (driver.PARKS); the next driver loads it.
            self.assertEqual([r["method"] for r in rooms], ["session/new", "session/load"])
            # One room, whichever way the path is spelled (macOS reaches /var/folders as /private/var/folders).
            self.assertEqual(len({os.path.realpath(r["cwd"]) for r in rooms}), 1, rooms)
            self.assertTrue(all(r["worker"] for r in rooms), rooms)

    def test_reject_credentials(self):
        for h in HARNESSES:
            with self.subTest(h=h), self.driver(h, rejected=True) as (p, account):
                events = self.reply(p, 1)
                self.assertEqual(events[-2]["code"], "no-credential", events)
                self.assertEqual(p.wait(timeout=3), 1)
                self.assertFalse((account / "sent").exists())
                self.assertFalse((account / account_runtime.RECEIPT).exists())
            with self.driver(h, receipt=False) as (p, account):
                error = self.read(p)
                self.assertEqual(error["code"], "no-credential")
                self.assertIn("config sign-in sample", error["fix"])
                self.assertEqual(p.wait(timeout=3), 1)
                self.assertFalse((account / "sent").exists())

    def test_keep_out_requires_scope_and_valid_path(self):
        for extra in (["--keep-out", "/data"], ["--limit", "cwd", "--keep-out", "/"]):
            with self.driver("codex", *extra) as (p, account):
                self.assertEqual(self.read(p)["code"], "other")
                self.assertEqual(p.wait(timeout=3), 1)
                self.assertFalse((account / "sent").exists())

    def test_no_sandbox_refuses_every_restriction(self):
        # A deploy login (--ssh-login) is a walled AI's, as the Claude driver has it: never the admin's.
        from nexus_rpc import broker_tools
        key, known_hosts = broker_tools.login_files("stella")
        login = json.dumps({"ai": "stella", "host": "web.example", "host_key": "web.example", "key": key,
                            "known_hosts": known_hosts, "name": "web", "port": 22, "user": "web-deploy"})
        with self.driver("codex", "--ssh-login", login) as (p, account):
            self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
        for extra in (["--no-sandbox", "--limit", "cwd"], ["--no-sandbox", "--keep-out", "/data"],
                      ["--no-sandbox", "--write-dir", "/tmp"], ["--no-sandbox", "--read-dir", "/tmp"],
                      ["--no-sandbox", "--ssh-login", login]):
            with self.subTest(extra=extra), self.driver("codex", *extra) as (p, account):
                self.assertEqual(self.read(p)["code"], "other")
                self.assertEqual(p.wait(timeout=3), 1)
                self.assertFalse((account / "sent").exists())

    def test_every_harness_takes_extra_write_and_read_directories(self):
        # ais.json's writable_dirs and readable_dirs (the Nexus parity audit, 2026-11-30): a Grok, Muse or
        # Antigravity AI with writable_dirs failed at start, and none took --read-dir.
        for provider in HARNESSES:
            with self.subTest(provider=provider), \
                    self.driver(provider, "--write-dir", os.path.realpath("/tmp"), "--read-dir", "/usr") as (p, account):
                self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
        for extra in (["--read-dir", "relative"], ["--write-dir", "/"]):
            with self.subTest(extra=extra), self.driver("grok", *extra) as (p, account):
                self.assertEqual(self.read(p)["code"], "other")
                self.assertFalse((account / "sent").exists())

    def test_advertised_scope(self):
        for provider in HARNESSES:
            with self.subTest(provider=provider), self.driver(provider, "--limit", "cwd", "--keep-out", "/extra") as (p, account):
                if "limit" in p.driver_features:
                    self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
                else:
                    self.assertEqual(self.read(p)["code"], "other")
                    self.assertFalse((account / "sent").exists())

    def test_codex_rejects_unexpected_profile_before_turn(self):
        for options in ([], ["--resume", "provider-session"]):
            with self.subTest(options=options), self.driver("codex", *options) as (p, home):
                (home / "wrong-profile").touch()
                events = self.reply(p, 1)
                self.assertIn("other", [e.get("code") for e in events])
                self.assertFalse((home / "sent").exists())
                self.assertTrue((home / account_runtime.RECEIPT).exists())

    def test_codex_reports_its_spawned_agents(self):
        # Codex 0.167's multi-agent v2, as the app server writes it on the spawning thread: three agents start, one
        # is given a message as it runs, and two end before the turn does; the third runs on past it, on the app
        # server the driver keeps for it, and stays counted through the next turn.
        def activity(kind, agent, thread="provider-session"):
            return {"method": "item/completed", "params": {"threadId": thread, "turnId": "t", "item": {
                "type": "subAgentActivity", "id": "call-" + agent, "kind": kind, "agentThreadId": agent,
                "agentPath": "/root/" + agent}}}
        script = [activity("started", "a"), activity("started", "b"), activity("started", "c"),
                  activity("interacted", "b"), activity("completed", "a"), activity("started", "x", thread="other"),
                  activity("completed", "b")]
        with self.driver("codex") as (p, home):
            (home / "codex-events.json").write_text(json.dumps(script))
            events = self.reply(p, 1)
            self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], [1, 2, 3, 2, 1])
            # Each with what it works on, as Codex named it (nexus_bus_status who).
            self.assertEqual([e.get("labels") for e in events if e["kind"] == "child-agents"],
                             [["/root/a"], ["/root/a", "/root/b"], ["/root/a", "/root/b", "/root/c"],
                              ["/root/b", "/root/c"], ["/root/c"]])
            self.assertEqual(events[-1]["outcome"], "ok", events)
            (home / "codex-events.json").unlink()
            events = self.reply(p, 2)
            self.assertEqual([e for e in events if e["kind"] == "child-agents"], [])

    def test_codex_reports_its_compaction(self):
        # Codex compacting the AI's context mid-turn (docs/compaction.md): a contextCompaction item's item/started and
        # item/completed on the AI's own thread, as Codex's app server protocol types say (generate-ts, 0.153.4), are
        # one start and one end, before the turn's done; a sub-agent's thread compacting shows nothing.
        def item(method, thread="provider-session"):
            return {"method": method, "params": {"threadId": thread, "turnId": "t", "item": {
                "type": "contextCompaction", "id": "c1"}}}
        script = [item("item/started"), item("item/started"), item("item/completed"),
                  item("item/started", thread="other"), item("item/completed", thread="other")]
        with self.driver("codex") as (p, home):
            (home / "codex-events.json").write_text(json.dumps(script))
            events = self.reply(p, 1)
            said = [(e["phase"], e.get("ok")) for e in events if e["kind"] == "compaction"]
            self.assertEqual(said, [("start", None), ("end", True)], events)
            kinds = [e["kind"] for e in events]
            self.assertLess(kinds.index("compaction"), kinds.index("done"))
            self.assertEqual(events[-1]["outcome"], "ok", events)

    def test_codex_turn_it_did_not_complete_keeps_its_agents(self):
        # The turn fails (Codex's turn/completed with status failed: a provider's refusal of that one turn) with an
        # agent still counted: the app server is up, so the driver keeps it, and the agent with it, said busy before
        # the done, and the next turn runs on it (Stella, 2026-12-18: each cyber_policy refusal reaped ~60 workers;
        # models/RpcWake.tla TurnRefused). It once reaped the app server and reported zero.
        script = [{"method": "item/completed", "params": {"threadId": "provider-session", "turnId": "t", "item": {
                      "type": "subAgentActivity", "id": "call-a", "kind": "started", "agentThreadId": "a",
                      "agentPath": "/root/a"}}},
                  {"method": "turn/completed", "params": {"threadId": "provider-session",
                                                          "turn": {"id": "t", "status": "failed"}}}]
        with self.driver("codex") as (p, home):
            (home / "codex-events.json").write_text(json.dumps(script))
            events = self.reply(p, 1)
            self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], [1])
            self.assertEqual(events[-1]["outcome"], "error", events)
            self.assertEqual(events[-2], {"kind": "busy", "busy": True})
            (home / "codex-events.json").unlink()
            events = self.reply(p, 2)
            self.assertEqual(events[-1]["outcome"], "ok", events)
            methods = (home / "methods.log").read_text().split()
            self.assertEqual((methods.count("initialize"), methods.count("turn/start")), (1, 2))

    def test_codex_recorded_agents_follow_the_app_server(self):
        # Codex 0.167.2's own notifications, recorded from its app server against a scripted Responses API
        # (fixtures/codex-0.167.2-*.json): two agents spawned and waited for; one left running as the turn ends; one
        # running when the parent is interrupted. The parent's own end is the fake's; an agent still running there
        # keeps the app server, and its count, past the done.
        for name, counts in (("two-wait", [1, 2, 1, 0]), ("leave", [1]), ("stop", [1])):
            notifications = json.loads((HERE / "fixtures" / f"codex-0.167.2-{name}.json").read_text())["notifications"]
            with self.subTest(name=name), self.driver("codex") as (p, home):
                (home / "codex-events.json").write_text(json.dumps(
                    [{"method": method, "params": params} for method, params in notifications]))
                events = self.reply(p, 1)
                self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], counts)
                self.assertEqual(events[-1]["outcome"], "ok", events)

    def test_codex_counts_a_background_program(self):
        # Codex 0.167.2 runs a command of the AI's that has not ended within exec_command's yield on in the background
        # (fixtures/codex-0.167.2-background-program.json): the AI shows working from its start; the driver keeps the
        # app server past the turn while it runs, and its end, which Codex writes after the turn's, drops the count.
        recorded = json.loads((HERE / "fixtures" / "codex-0.167.2-background-program.json").read_text())
        with self.driver("codex") as (p, home):
            (home / "codex-events.json").write_text(json.dumps(
                [{"method": method, "params": params} for method, params in recorded["notifications"]]))
            (home / "after-turn.json").write_text(json.dumps(
                [{"method": method, "params": params} for method, params in recorded["after_turn"]]))
            events = self.reply(p, 1)
            self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], [1])
            self.assertEqual(events[-1]["outcome"], "ok", events)
            self.assertEqual(self.read(p), {"kind": "child-agents", "count": 0})
        # On a host kept past the turn the program counts from the turn's end, which it outlived, and its end, which
        # Codex writes after the turn's, drops it.
        seen = []
        turn = type("Turn", (), {"program": lambda self, key, running: seen.append((key, running))})()
        agents = backends.CodexAgents("provider-session")
        ended = ("turn/completed", {"threadId": "provider-session", "turn": {"id": "t", "status": "completed"}})
        for method, params in recorded["notifications"] + [ended] + recorded["after_turn"]:
            backends.codex_programs(turn, agents, method, params)
        self.assertEqual(seen, [(("provider-session", "call_1"), True), (("provider-session", "call_1"), False)])

    def test_codex_counts_no_command_that_ends_within_its_call(self):
        # Glenn, 2026-12-01: "phantom flashes of cells in the knight rider bar for a few frames". Every command Codex's
        # shell runs is a commandExecution item from item/started (inProgress) to item/completed; one that ends within
        # its exec_command call, as almost all do, is no background program and never moves the count. One whose call
        # returned with it running (its model speaks again while it runs, or its turn ends) counts until it ends.
        recorded = json.loads((HERE / "fixtures" / "codex-0.167.2-background-program.json").read_text())
        started = recorded["notifications"][-1]
        ended = recorded["after_turn"][-1]
        assert started[1]["item"]["type"] == "commandExecution" and ended[0] == "item/completed"

        def command(key, method):
            params = json.loads(json.dumps(started[1] if method == "item/started" else ended[1]))
            params["item"]["id"] = key
            return (method, params)

        def sampled(kind, thread="provider-session"):
            return ("item/started", {"threadId": thread, "turnId": "t", "item": {"type": kind, "id": f"{kind}-1"}})

        def counts(script):
            counted, shown = set(), []
            turn = type("Turn", (), {"program": lambda self, key, running: (
                counted.add if running else counted.discard)(key) or shown.append(len(counted))})()
            agents = backends.CodexAgents("provider-session")
            for method, params in script:
                backends.codex_programs(turn, agents, method, params)
            return [n for i, n in enumerate(shown) if i == 0 or n != shown[i - 1]]

        # Three commands, each ending within its call, between the model's steps: nothing counts.
        quick = []
        for key in ("c1", "c2", "c3"):
            quick += [sampled("reasoning"), command(key, "item/started"), command(key, "item/completed")]
        self.assertEqual(max(counts(quick + [sampled("agentMessage")]), default=0), 0)
        # Two in parallel, one response's calls: neither counts while both are in their calls.
        self.assertEqual(max(counts([command("p1", "item/started"), command("p2", "item/started"),
                                     command("p1", "item/completed"), command("p2", "item/completed")]),
                             default=0), 0)
        # A command whose call returned (the model's next step starts while it runs) counts until it ends.
        self.assertEqual(counts([command("bg", "item/started"), sampled("reasoning"), command("bg", "item/completed")]),
                         [1, 0])
        self.assertEqual(counts([command("bg", "item/started"), sampled("agentMessage"),
                                 command("bg", "item/completed")]), [1, 0])
        # Another thread's step says nothing about this thread's call.
        self.assertEqual(max(counts([command("x", "item/started"), sampled("reasoning", thread="other"),
                                     command("x", "item/completed")]), default=0), 0)

    def test_muse_reports_its_subagents(self):
        # Muse's subagent and reminder-agent items on the turn's session: two start, one is updated as it runs and
        # ends, one never reports its end and ends with the host. A tool call and another session's subagent do not
        # count.
        def item(method, kind, key, status, session="provider-session"):
            return {"method": method, "params": {"sessionId": session, "viewCursor": "c", "item": {
                "itemId": key, "turnId": "t", "kind": kind, "status": status}}}
        script = [item("item/started", "subagent", "a", "inProgress"),
                  item("item/started", "reminderChild", "r", "inProgress"),
                  item("item/started", "toolCall", "x", "inProgress"),
                  item("item/started", "subagent", "z", "inProgress", session="other"),
                  item("item/updated", "subagent", "a", "inProgress"),
                  item("item/completed", "subagent", "a", "completed")]
        with self.driver("muse") as (p, home):
            (home / "muse-events.json").write_text(json.dumps(script))
            events = self.reply(p, 1)
            # The reminder agent still runs as the turn ends: the host is kept for it, and its count stays.
            self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], [1, 2, 1])
            self.assertEqual(events[-1]["outcome"], "ok", events)

    def test_muse_host_start_closes_the_children_its_last_host_left(self):
        # models/MuseRoster.tla: the roster a new host reads back holds children of the host that stopped; the driver
        # closes each one not ended before the turn, and leaves the ended ones. A functional test (the fake harness
        # runs as a process); test_muse_roster.py holds the same rules as unit tests.
        def row(child, status):
            return {"subagentId": child, "agentPath": f"main/{child}", "depth": 1, "controlStatus": status,
                    "resultReady": status == "resultReady"}
        roster = [row("subagent-1", "running"), row("subagent-2", "accepted"), row("subagent-3", "resultReady"),
                  row("subagent-4", "recoveryPending"), row("subagent-5", "closed")]
        with self.driver("muse") as (p, home):
            (home / "muse-roster.json").write_text(json.dumps(roster))
            events = self.reply(p, 1)
            self.assertEqual(events[-1]["outcome"], "ok", events)
            closed = [json.loads(line) for line in (home / "closed.jsonl").read_text().splitlines()]
            self.assertEqual(closed, ["subagent-1", "subagent-2", "subagent-4"])
            methods = (home / "methods.log").read_text().splitlines()
            self.assertLess(methods.index("subagent/close"), methods.index("turn/start"))

    def test_muse_resume_settles_the_sessions_unfinished_children_in_its_log(self):
        # A driver that resumes a Muse session closes, in the session's own log, each child its last host left
        # unfinished, before the new host reads it (muse_account.settle_session_subagents, from Turn.run): Muse
        # otherwise goes on counting it against the root's slots. A functional test (the driver and the fake harness
        # run as processes); test_muse_account.py holds the read's rules as unit tests.
        sid = "01a24dcc-eb12-74e1-80a9-31a8064f82a7"
        with tempfile.TemporaryDirectory() as root:
            # The account's home as self.driver makes it, private to its owner whatever this process's umask (the
            # driver refuses any other), then the session's folder as Muse lays it out.
            account = Path(root) / ".nexus/server/harness/muse/sample"
            account.mkdir(parents=True)
            account.chmod(0o700)
            log = account / ".local/share/muse/sessions/2026/12/06" / sid
            log.mkdir(parents=True)
            log = log / "session.jsonl"

            def row(sequence, kind, **record):
                return json.dumps({
                    "schema_version": 1, "id": f"record-{sequence}", "stream": {"kind": "session", "id": sid},
                    "sequence": sequence, "recorded_at": 1_700_000_000_000_000 + sequence, "record_type": "event",
                    "durability": "durable", "causation_id": None, "payload_type": f"subagent.control.{kind}",
                    "payload_schema_version": 1,
                    "payload": {"kind": "subagent_control", "record": {"kind": kind, **record}}})
            (account / "session-id").write_text(sid)
            log.write_text(row(1, "spawn_accepted", subagent_id="subagent-1") + "\n"
                           + row(2, "spawn_accepted", subagent_id="subagent-2") + "\n"
                           + row(3, "result_ready", subagent_id="subagent-2") + "\n")
            with self.driver("muse", "--resume", sid, root=root) as (p, home):
                self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
                records = [json.loads(line)["payload"]["record"] for line in log.read_text().splitlines()]
                self.assertEqual(records[3:], [
                    {"kind": "status_updated", "subagent_id": "subagent-1", "control_status": "closed"}])

    def test_muse_subagents_outlive_the_turn_and_wake_the_ai(self):
        # Muse 1.4.25 kept alive after the AI's turn ended with a worker running (fixtures/muse-1.4.25-subagent-
        # after-turn.json): the worker's end comes after the turn's done, then Muse begins a turn of its own with the
        # result. The driver keeps the host, writes a wake naming the result, and the server's wake send takes Muse's
        # own turn: its reply is the turn's text, and no prompt goes to Muse for it.
        recorded = json.loads((HERE / "fixtures" / "muse-1.4.25-subagent-after-turn.json").read_text())
        messages = json.loads(json.dumps(recorded["messages"]).replace(recorded["session"], "provider-session"))
        ends = [i for i, (method, _) in enumerate(messages) if method == "turn/completed"]
        def script(part):
            return [{"method": method, "params": params} for method, params in part
                    if method not in {"approval/request"} and params.get("sessionId") == "provider-session"]
        during = [e for e in script(messages[:ends[0]]) if e["params"].get("item", {}).get("kind") == "subagent"]
        with self.driver("muse") as (p, home):
            (home / "muse-events.json").write_text(json.dumps(during))
            (home / "after-turn.json").write_text(json.dumps(script(messages[ends[0] + 1:ends[1] + 1])))
            events = self.reply(p, 1)
            self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], [1])
            self.assertEqual(events[-1]["outcome"], "ok", events)
            # The kept host is said busy before the turn's done, so the server never shows the AI stopped while it
            # runs (models/RpcWake.tla GreyMeansStopped).
            self.assertEqual(events[-2], {"kind": "busy", "busy": True})
            after = [self.read(p), self.read(p)]
            self.assertEqual(after[0], {"kind": "child-agents", "count": 0})
            self.assertEqual(after[1]["kind"], "wake")
            self.assertEqual(after[1]["prompt"], "1 sub-agent finished:\n- worker: SUBAGENT-RESULT-5")
            self.send(p, "send", turn=2, prompt=after[1]["prompt"], wake=True)
            events = []
            while not events or events[-1]["kind"] != "done":
                events.append(self.read(p))
            # The wake's turn, Muse's or Grok's own, carries the one model call its fixture records: 10 in, 5 out.
            self.assertEqual(events[-1], {"kind": "done", "turn": 2, "outcome": "ok", "usage": {
                "input_tokens": 10, "output_tokens": 5, "cache_read_tokens": 0, "cache_write_tokens": 0}})
            # The wake's turn ends with nothing on the host: it is reaped, and said not busy before the done (and its
            # settled, which comes just before the done).
            self.assertEqual(events[-3:-1], [{"kind": "busy", "busy": False}, {"kind": "settled", "turn": 2, "aborted": False}])
            wake_reply = [i["text"] for m, i in ((m, pr.get("item", {})) for m, pr in messages[ends[0]:ends[1]])
                          if m == "item/completed" and i.get("kind") == "agentMessage"]
            self.assertEqual([e["delta"] for e in events if e["kind"] == "text"], wake_reply)
            methods = (home / "methods.log").read_text().split()
            self.assertEqual((methods.count("initialize"), methods.count("turn/start")), (1, 1))

    def test_muse_tools_forfeited_are_reconnected_and_a_host_left_without_them_is_replaced(self):
        # models/ToolLink.tla, 2026-12-01: Muse forfeits its connection to the Nexus tools when a call passes its
        # deadline, and reconnects it only when told. A sub-agent keeps the host past the turn, as one did that day.
        def item(key, status):
            return {"method": "item/started", "params": {"sessionId": "provider-session", "viewCursor": "c", "item": {
                "itemId": key, "turnId": "t", "kind": "subagent", "status": status, "controlStatus": "running"}}}
        forfeit = {"method": "mcpServer/forfeited", "params": {
            "sessionId": "provider-session", "server": "nexus", "reason": "operationTimeout",
            "consecutiveFailedReconnects": 0}}
        for refuse in (False, True):
            with self.subTest(refuse=refuse), self.driver("muse") as (p, home):
                self.send(p, "server", features=["native-bus"])
                (home / "muse-events.json").write_text(json.dumps([item("a", "inProgress"), forfeit]))
                if refuse:
                    (home / "reconnect-refuse").touch()
                events = self.reply(p, 1)
                self.assertEqual(events[-1]["outcome"], "ok", events)
                asked = home / "reconnects.jsonl"
                for _ in range(100):    # the fake reads the request after the turn's own lines (a process: real time)
                    if asked.exists() and len(asked.read_text().splitlines()) == (3 if refuse else 1):
                        break
                    time.sleep(0.05)
                self.assertEqual([json.loads(line) for line in asked.read_text().splitlines()],
                                 [{"sessionId": "provider-session", "server": "nexus"}] * (3 if refuse else 1))
                (home / "muse-events.json").unlink()
                time.sleep(0.5)     # the refusals' answers read on the kept host before the next turn
                events = self.reply(p, 2)
                self.assertEqual(events[-1]["outcome"], "ok", events)
                methods = (home / "methods.log").read_text().split()
                # Tools that could not be reconnected: the next turn runs on a new host. Reconnected: on the same one.
                self.assertEqual(methods.count("initialize"), 2 if refuse else 1)

    def test_grok_reports_its_sub_agents(self):
        # Grok 1.0.88's own notifications during the prompt (fixtures/grok-1.0.88-task-*.json), on the fake's
        # session: one worker waited for, its end before the turn's done; one left running when the prompt ends,
        # kept counted: the driver keeps the harness for it.
        for name, counts in (("wait", [1, 0]), ("leave", [1])):
            recorded = json.loads((HERE / "fixtures" / f"grok-1.0.88-task-{name}.json").read_text())
            script = json.loads(json.dumps(
                [{"method": method, "params": params} for method, params in recorded["notifications"]])
                .replace(recorded["session"], "provider-session"))
            with self.subTest(name=name), self.driver("grok") as (p, home):
                (home / "acp-events.json").write_text(json.dumps(script))
                events = self.reply(p, 1)
                self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], counts)
                self.assertEqual(events[-1]["outcome"], "ok", events)
                kinds = [e["kind"] for e in events]
                self.assertLess(len(kinds) - 1 - kinds[::-1].index("child-agents"), kinds.index("done"))

    def test_grok_subagents_outlive_the_turn_and_wake_the_ai(self):
        # Grok 1.0.88 kept alive after the AI's prompt ended with a background worker running (fixtures/grok-1.0.88-
        # subagent-after-turn.json): subagent_finished comes after the turn's done, then Grok begins a turn of its own
        # with the result. The driver keeps the host, writes a wake naming the result, and the server's wake send takes
        # Grok's own turn: its reply is the turn's text, and no prompt goes to Grok for it.
        recorded = json.loads((HERE / "fixtures" / "grok-1.0.88-subagent-after-turn.json").read_text())
        messages = json.loads(json.dumps(recorded["messages"]).replace(recorded["session"], "provider-session"))
        def turn_end(i):
            update = messages[i][1].get("update") or {}
            return update.get("sessionUpdate") == "turn_completed" and str(update.get("prompt_id")).startswith("subagent-")
        first = next(i for i, (method, _) in enumerate(messages) if method == "_x.ai/session/prompt_complete")
        wake_end = next(i for i in range(len(messages)) if turn_end(i))
        def script(part):
            # Grok's own requests, and its setup progress (whose params name a method), are not the turn's.
            return [{"method": method, "params": params} for method, params in part
                    if method not in ("session/request_permission", "_x.ai/session/setup")]
        with self.driver("grok") as (p, home):
            (home / "acp-events.json").write_text(json.dumps(script(messages[:first])))
            (home / "after-turn.json").write_text(json.dumps(script(messages[first:wake_end + 1])))
            events = self.reply(p, 1)
            self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], [1])
            self.assertEqual(events[-1]["outcome"], "ok", events)
            after = [self.read(p), self.read(p)]
            self.assertEqual(after[0], {"kind": "child-agents", "count": 0})
            self.assertEqual(after[1]["kind"], "wake")
            finished, = [u["update"] for _, u in messages if (u.get("update") or {}).get("sessionUpdate") == "subagent_finished"]
            self.assertEqual(after[1]["prompt"], f"1 sub-agent finished:\n- {finished['subagent_id']}: {finished['output']}")
            self.send(p, "send", turn=2, prompt=after[1]["prompt"], wake=True)
            events = []
            while not events or events[-1]["kind"] != "done":
                events.append(self.read(p))
            # The wake's turn, Muse's or Grok's own, carries the one model call its fixture records: 10 in, 5 out.
            self.assertEqual(events[-1], {"kind": "done", "turn": 2, "outcome": "ok", "usage": {
                "input_tokens": 10, "output_tokens": 5, "cache_read_tokens": 0, "cache_write_tokens": 0}})
            start = max(i for i in range(wake_end) if messages[i][0] == "_x.ai/queue/changed" and messages[i][1].get("runningPromptId"))
            wake_reply = [pr["update"]["content"]["text"] for m, pr in messages[start:wake_end]
                          if m == "session/update" and pr["update"].get("sessionUpdate") == "agent_message_chunk"
                          and pr.get("sessionId") == "provider-session"]
            self.assertEqual([e["delta"] for e in events if e["kind"] == "text"], wake_reply)
            methods = (home / "methods.log").read_text().split()
            self.assertEqual((methods.count("initialize"), methods.count("session/prompt")), (1, 1))

    def test_codex_subagents_outlive_the_turn_and_wake_the_ai(self):
        # Codex 0.167.2 kept alive after the AI's turn ended with a spawned agent running (fixtures/codex-0.167.2-
        # subagent-after-turn.json): the agent's thread completes after the turn's done, and Codex begins no turn of
        # its own. The driver keeps the app server, gathers the agent's result from its thread, writes a wake, and
        # gives the result in full as the wake turn's prompt, on the same app server.
        recorded = json.loads((HERE / "fixtures" / "codex-0.167.2-subagent-after-turn.json").read_text())
        messages = json.loads(json.dumps(recorded["messages"]).replace(recorded["session"], "provider-session"))
        def root_end(i):
            method, params = messages[i]
            return method == "turn/completed" and params.get("threadId") == "provider-session"
        first = next(i for i in range(len(messages)) if root_end(i))
        done = next(i for i in range(first, len(messages)) if messages[i][0] == "item/completed"
                    and messages[i][1].get("item", {}).get("kind") == "completed")
        def script(part):
            return [{"method": method, "params": params} for method, params in part]
        child = next(p for m, p in messages[first + 1:done] if m == "turn/completed")
        result, = [i["text"] for i in child["turn"]["items"] if i.get("type") == "agentMessage"]
        path, = {p["item"]["agentPath"] for _, p in messages if p.get("item", {}).get("type") == "subAgentActivity"}
        with self.driver("codex") as (p, home):
            (home / "any-prompt").touch()
            (home / "codex-events.json").write_text(json.dumps(script(messages[:first])))
            (home / "after-turn.json").write_text(json.dumps(script(messages[first + 1:done + 1])))
            events = self.reply(p, 1)
            self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], [1])
            self.assertEqual(events[-1]["outcome"], "ok", events)
            after = [self.read(p), self.read(p)]
            self.assertEqual(after[0], {"kind": "child-agents", "count": 0})
            self.assertEqual(after[1], {"kind": "wake", "prompt": f"1 sub-agent finished:\n- {path}: {result}"})
            # A change of effort between turns goes with the next turn on the kept app server.
            self.send(p, "settings", effort="high")
            self.send(p, "send", turn=2, prompt=after[1]["prompt"], wake=True)
            events = []
            while not events or events[-1]["kind"] != "done":
                events.append(self.read(p))
            self.assertEqual(events[-1], {"kind": "done", "turn": 2, "outcome": "ok"})
            given = json.loads((home / "images.json").read_text())["text"]
            self.assertIn(f"Sub-agent {path} finished. Its result:\n{result}", given)
            self.assertNotIn("---", given)      # a wake's turn has the results alone
            methods = (home / "methods.log").read_text().split()
            self.assertEqual((methods.count("initialize"), methods.count("turn/start")), (1, 2))
            efforts = [json.loads(e) for e in (home / "turn-efforts.jsonl").read_text().splitlines()]
            self.assertEqual(efforts, [None, "high"])

    def codex_in_turn(self, waited):
        """Codex 0.167.2's sub-agent of fixtures/codex-0.167.2-subagent-after-turn.json, its thread's turn completing
        inside the AI's turn instead of after it (the AI went on working past it), and, when `waited`, the AI's
        wait_agent call completing after that (fixtures/codex-0.167.2-subagent-interrupt-wait.json's
        collabAgentToolCall item). Returns the session's path and result, and the driver and its home, open."""
        recorded = json.loads((HERE / "fixtures" / "codex-0.167.2-subagent-after-turn.json").read_text())
        messages = json.loads(json.dumps(recorded["messages"]).replace(recorded["session"], "provider-session"))
        first = next(i for i, (m, p) in enumerate(messages)
                     if m == "turn/completed" and p.get("threadId") == "provider-session")
        done = next(i for i in range(first, len(messages)) if messages[i][0] == "item/completed"
                    and messages[i][1].get("item", {}).get("kind") == "completed")
        child = next(p for m, p in messages[first + 1:done] if m == "turn/completed")
        result, = [i["text"] for i in child["turn"]["items"] if i.get("type") == "agentMessage"]
        path, = {p["item"]["agentPath"] for _, p in messages if p.get("item", {}).get("type") == "subAgentActivity"}
        inside = messages[:first] + messages[first + 1:done + 1]
        if waited:
            inside.append(("item/completed", {"threadId": "provider-session", "turnId": "t", "item": {
                "type": "collabAgentToolCall", "tool": "wait", "id": "call_9", "status": "completed",
                "agentsStates": {}, "receiverThreadIds": [], "senderThreadId": "provider-session"}}))
        return path, result, [{"method": m, "params": p} for m, p in inside]

    def test_codex_result_of_an_agent_ended_in_the_turn_wakes_the_ai(self):
        # An agent that ends inside the AI's turn, which the AI did not wait for: its result is the AI's only through
        # wait_agent on the same app server, so the driver keeps the host, holds the result and wakes the AI with it
        # (models/RpcWake.tla, Keeps("fixed"); witnesses/WWakeRunningOnly is the driver before, which reaped it).
        path, result, script = self.codex_in_turn(waited=False)
        with self.driver("codex") as (p, home):
            (home / "any-prompt").touch()
            (home / "codex-events.json").write_text(json.dumps(script))
            events = self.reply(p, 1)
            self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], [1, 0])
            self.assertEqual(events[-1]["outcome"], "ok", events)
            # No agent runs, but the host holds a result it will wake the AI with: busy, said before the done, so
            # the AI never shows stopped and waiting for input meanwhile (models/RpcWake.tla GreyMeansStopped).
            self.assertEqual(events[-2], {"kind": "busy", "busy": True})
            # The person's next prompt, sent at once: the driver's wake comes before it, or the prompt crosses it, and
            # either way that turn gives the AI the result ahead of the prompt, on the same app server.
            events = self.reply(p, 2)
            self.assertEqual(events[-1], {"kind": "done", "turn": 2, "outcome": "ok"})
            wakes = [e for e in events if e["kind"] == "wake"]
            self.assertIn(wakes, ([], [{"kind": "wake", "prompt": f"1 sub-agent finished:\n- {path}: {result}"}]))
            given = json.loads((home / "images.json").read_text())["text"]
            self.assertIn(f"Sub-agent {path} finished. Its result:\n{result}", given)
            methods = (home / "methods.log").read_text().split()
            self.assertEqual((methods.count("initialize"), methods.count("turn/start")), (1, 2))

    def test_codex_result_the_ai_waited_for_in_the_turn_is_not_given_again(self):
        # The same agent, and the AI's wait_agent completing after its end: the AI has the result, so the turn's end
        # reaps the app server as before, with no wake, and the next turn is a new one without it.
        path, result, script = self.codex_in_turn(waited=True)
        with self.driver("codex") as (p, home):
            (home / "any-prompt").touch()
            (home / "codex-events.json").write_text(json.dumps(script))
            events = self.reply(p, 1)
            self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], [1, 0])
            self.assertEqual(events[-1]["outcome"], "ok", events)
            events = self.reply(p, 2)
            self.assertEqual(events[-1]["outcome"], "ok", events)
            self.assertNotIn("wake", [e["kind"] for e in events])
            given = json.loads((home / "images.json").read_text())["text"]
            self.assertNotIn(result, given)
            methods = (home / "methods.log").read_text().split()
            self.assertEqual(methods.count("initialize"), 2)

    def test_settings_changed_between_turns_reach_a_kept_host(self):
        # A model or effort the person chooses between turns takes effect on the next turn, also when that turn runs on
        # the host the last one kept for its sub-agents. Each harness is kept by a sub-agent still running (or a result
        # held) as its first turn ends; Antigravity's is parked (driver.PARKS), and its next turn runs on it too.
        def lines(home, name):
            path = home / name
            return [json.loads(x) for x in path.read_text().splitlines()] if path.exists() else []
        _, _, codex_script = self.codex_in_turn(waited=False)
        reminder = [{"method": "item/started", "params": {"sessionId": "provider-session", "viewCursor": "c", "item": {
            "itemId": "r", "turnId": "t", "kind": "reminderChild", "status": "inProgress"}}}]
        recorded = json.loads((HERE / "fixtures" / "grok-1.0.88-task-leave.json").read_text())
        grok_script = json.loads(json.dumps([{"method": m, "params": p} for m, p in recorded["notifications"]])
                                 .replace(recorded["session"], "provider-session"))
        kept = {"codex": ("codex-events.json", codex_script), "muse": ("muse-events.json", reminder),
                "grok": ("acp-events.json", grok_script), "antigravity": None}
        cases = [("codex", "model", "two"), ("codex", "effort", "high"), ("muse", "model", "two"),
                 ("muse", "effort", "high"), ("grok", "model", "two"), ("grok options", "model", "gemini-4-carbon"),
                 ("grok options", "effort", "high"), ("antigravity", "model", "gemini-4-carbon"),
                 ("antigravity", "effort", "high")]
        for kind, setting, value in cases:
            harness = kind.split()[0]
            with self.subTest(kind=kind, setting=setting), self.driver(harness) as (p, home):
                (home / "any-prompt").touch()
                if kind.endswith("options"):
                    (home / "acp-config-options").touch()
                if kept[harness]:
                    (home / kept[harness][0]).write_text(json.dumps(kept[harness][1]))
                self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
                self.send(p, "settings", **{setting: value})
                self.assertEqual(self.reply(p, 2)[-1]["outcome"], "ok")
                methods = (home / "methods.log").read_text().split()
                self.assertEqual(methods.count("initialize"), 1 if kept[harness] or harness in driver.PARKS else 2)
                if harness in ("codex", "muse") and setting == "effort":
                    self.assertEqual(lines(home, "turn-efforts.jsonl"), [None, value])
                elif kind.endswith("options") or harness == "antigravity":
                    self.assertEqual(lines(home, "config-calls.jsonl")[-1], {
                        "prompt": value if setting == "model" else "gemini-4-neon",
                        "effort": value if setting == "effort" else None})
                else:
                    self.assertEqual(lines(home, "model-calls.jsonl")[-1:], [value])

    def test_antigravity_reports_its_sub_agents(self):
        # Antigravity 1.5.16's own notifications during the prompt (fixtures/antigravity-1.5.16-subagent-*.json), on
        # the fake's session: a nexus-worker it started, counted until the prompt ends (agy keeps the prompt open
        # while a sub-agent runs and reports no end of its own), then zero before the turn's done; a refused type
        # counts nothing.
        for name, counts in (("spawn", [1, 0]), ("refused", [])):
            recorded = json.loads((HERE / "fixtures" / f"antigravity-1.5.16-subagent-{name}.json").read_text())
            script = json.loads(json.dumps(
                [{"method": method, "params": params} for method, params, *rest in recorded["messages"]
                 if method == "session/update"]).replace(recorded["session"], "provider-session"))
            with self.subTest(name=name), self.driver("antigravity") as (p, home):
                (home / "acp-events.json").write_text(json.dumps(script))
                events = self.reply(p, 1)
                self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], counts)
                self.assertEqual(events[-1]["outcome"], "ok", events)
                if counts:
                    kinds = [e["kind"] for e in events]
                    self.assertLess(len(kinds) - 1 - kinds[::-1].index("child-agents"), kinds.index("done"))

    def test_antigravity_turns_run_in_one_process(self):
        # agy 1.5.20 tells the AI "All your subagents and background tasks have been stopped due to server restart" on
        # the first prompt after it loads a conversation into a new process, however the last one ended (cortex
        # processLoadedTrajectory, executeOne). So a turn that ends well parks the host: the next turn runs in it, with
        # no second initialize or session/load, and nothing is said busy or counted while it waits (Emma, 2026-12-01).
        with self.driver("antigravity") as (p, home):
            for turn in (1, 2, 3):
                events = self.reply(p, turn)
                self.assertEqual(events[-1]["outcome"], "ok", events)
                self.assertNotIn({"kind": "busy", "busy": True}, events)
                self.assertFalse([e for e in events if e["kind"] == "child-agents" and e["count"]], events)
            methods = (home / "methods.log").read_text().splitlines()
            self.assertEqual([m for m in methods if m in {"initialize", "session/new", "session/load"}],
                             ["initialize", "session/new"], methods)
            self.assertEqual(methods.count("session/prompt"), 3, methods)

    def test_antigravity_sub_agents_counted_afresh_on_a_parked_host(self):
        # agy keeps its prompt open while a sub-agent runs: at the prompt's end none does, so the count goes to zero
        # and the next turn on the parked host counts only its own.
        recorded = json.loads((HERE / "fixtures" / "antigravity-1.5.16-subagent-spawn.json").read_text())
        script = json.loads(json.dumps(
            [{"method": method, "params": params} for method, params, *rest in recorded["messages"]
             if method == "session/update"]).replace(recorded["session"], "provider-session"))
        with self.driver("antigravity") as (p, home):
            (home / "acp-events.json").write_text(json.dumps(script))
            for turn in (1, 2):
                events = self.reply(p, turn)
                self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], [1, 0], events)
            self.assertEqual((home / "methods.log").read_text().splitlines().count("initialize"), 1)

    def test_a_parked_antigravity_host_outlives_no_sign_out(self):
        # The account signed out between turns: the parked host goes, and the turn fails as any signed-out one does.
        with self.driver("antigravity") as (p, home):
            self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
            (home / account_runtime.RECEIPT).unlink()
            events = self.reply(p, 2)
            self.assertEqual(events[-2]["code"], "no-credential", events)
            methods = (home / "methods.log").read_text().splitlines()
            self.assertEqual(methods.count("session/prompt"), 1, methods)

    def test_authentication_required_with_no_network_keeps_the_login(self):
        # The Studio, 2026-12-03, at boot: DNS not up, agy's token refresh failed, and it answered "Authentication
        # required"; nexus took that as a lost login and showed emma signed out. With a network cause beside it (the
        # harness's stderr, or a sign-in host that does not answer) it is "can't reach <provider>": the receipt stays,
        # the driver goes on, and the server retries. Every harness the driver runs.
        causes = (("stderr", "W1203 keyringAuth: token validation failed due to network error (token may still be "
                             "valid): dial tcp: lookup oauth2.googleapis.com: no such host", None),
                  ("probe", "", "no DNS answer"))
        for h in HARNESSES:
            for how, stderr, down in causes:
                env = {"NEXUS_TEST_UNREACHABLE": down} if down else {}
                with self.subTest(h=h, how=how), patch.dict(os.environ, env), self.driver(h) as (p, account):
                    (account / "auth-required").write_text(stderr)
                    events = self.reply(p, 1)
                    error = events[-2]
                    self.assertEqual(error["code"], "unreachable", events)
                    self.assertIn("Can't reach " + reach.PROVIDERS[h][0], error["cause"])
                    self.assertTrue((account / account_runtime.RECEIPT).exists())
                    self.assertFalse((account / "sent").exists())
                    # Not fatal: the driver takes the next turn, which goes well once the provider answers.
                    (account / "auth-required").unlink()
                    self.assertEqual(self.reply(p, 2)[-1]["outcome"], "ok")

    def test_authentication_required_with_the_network_up_is_a_lost_login(self):
        # No network cause: the refusal stands, as before (test_reject_credentials).
        for h in HARNESSES:
            with self.subTest(h=h), self.driver(h) as (p, account):
                (account / "auth-required").write_text("")
                events = self.reply(p, 1)
                self.assertEqual(events[-2]["code"], "no-credential", events)
                self.assertEqual(p.wait(timeout=3), 1)
                self.assertFalse((account / account_runtime.RECEIPT).exists())

    def prompts_given(self, home):
        """The last prompt's text as the harness took it (the fake keeps it in images.json)."""
        return json.loads((home / "images.json").read_text())["text"]

    def _send_and_collect(self, p, turn, prompt, **extra):
        self.send(p, "send", turn=turn, prompt=prompt, **extra)
        events = []
        while not events or events[-1]["kind"] != "done":
            events.append(self.read(p))
        return events

    def test_antigravity_silent_turn_completion_on_wake_peer_or_post_tool(self):
        err_msg = "Model output must contain either output text or tool calls."
        err_usage = {"inputTokens": 500, "outputTokens": 0, "cachedReadTokens": 100}
        with self.driver("antigravity") as (p, home):
            (home / "any-prompt").touch()
            (home / "prompt-errors.json").write_text(json.dumps({
                "response": {"error": {"code": -32603, "message": err_msg, "data": {"usage": err_usage}}},
            }))
            # 1. Peer bus turn with silent completion -> done ok, usage preserved, no error, host stays parked.
            ev1 = self._send_and_collect(
                p, 1, "Nexus message from rowan (id nx-42)\nSent: 2026-12-06T21:00:00Z\n\nack")
            self.assertFalse(any(e["kind"] == "error" for e in ev1), ev1)
            self.assertEqual(ev1[-1]["outcome"], "ok", ev1)
            self.assertEqual(ev1[-1].get("usage"),
                             {"input_tokens": 400, "output_tokens": 0, "cache_read_tokens": 100}, ev1)

            # 2. Scheduled Note/Timer wake envelope and explicit wake=True -> done ok, no error.
            ev2 = self._send_and_collect(
                p, 2, "Note from emma, set for 2026-12-06T21:00:00Z (posted 2026-12-06T20:55:00Z; id nw-1-1)\n\ncheck")
            self.assertFalse(any(e["kind"] == "error" for e in ev2), ev2)
            self.assertEqual(ev2[-1]["outcome"], "ok", ev2)

            ev3 = self._send_and_collect(p, 3, "Sub-agents finished.", wake=True)
            self.assertFalse(any(e["kind"] == "error" for e in ev3), ev3)
            self.assertEqual(ev3[-1]["outcome"], "ok", ev3)

            # 3. Direct human prompt that executed a tool call -> done ok, no error, host still parked (1 session/new).
            (home / "prompt-errors.json").write_text(json.dumps({
                "events": [{
                    "method": "session/update",
                    "params": {
                        "sessionId": "provider-session",
                        "update": {"sessionUpdate": "tool_call", "toolCallId": "tc-1", "name": "nexus_bus_send",
                                   "status": "completed"},
                    },
                }],
                "response": {"error": {"code": -32603, "message": err_msg, "data": {"usage": err_usage}}},
            }))
            ev4 = self._send_and_collect(p, 4, "Send the status update on the bus.")
            self.assertFalse(any(e["kind"] == "error" for e in ev4), ev4)
            self.assertEqual(ev4[-1]["outcome"], "ok", ev4)
            methods_so_far = [m for m in (home / "methods.log").read_text().splitlines()
                              if m in {"session/new", "session/load"}]
            self.assertEqual(methods_so_far, ["session/new"], methods_so_far)

            # 4. Direct human prompt with ZERO tool calls and ZERO text output -> still raises harness error!
            (home / "prompt-errors.json").write_text(json.dumps({
                "response": {"error": {"code": -32603, "message": err_msg}},
            }))
            ev5 = self._send_and_collect(p, 5, "What is 2 + 2?")
            errors = [e for e in ev5 if e["kind"] == "error"]
            self.assertEqual(len(errors), 1, ev5)
            self.assertEqual(errors[0]["code"], "harness", errors)
            self.assertEqual(ev5[-1]["outcome"], "error", ev5)

        # Grok is unaffected: same error on a peer prompt still fails.
        with self.driver("grok") as (p_grok, home_grok):
            (home_grok / "any-prompt").touch()
            (home_grok / "prompt-errors.json").write_text(json.dumps({
                "response": {"error": {"code": -32603, "message": err_msg}},
            }))
            ev_g = self._send_and_collect(
                p_grok, 1, "Nexus message from rowan (id nx-42)\nSent: 2026-12-06T21:00:00Z\n\nack")
            self.assertEqual(ev_g[-1]["outcome"], "error", ev_g)

    def test_antigravity_silent_peer_turn_behind_a_return_summary(self):
        # Rough edge 27 (Emma, 2026-12-08): a peer turn that opens after an interruption carries the return summary
        # ahead of the bus message, so its first line is no "Nexus message from"; the server says it is peer talk
        # (send's peer), and its silent end is a clean done, never an error that forces a retry turn.
        err_msg = "Model output must contain either output text or tool calls, these cannot both be empty."
        prompt = ("[nexus: since you were last here]\nWaiting for you, oldest first:\n- from rowan, sent 2026-12-08 "
                  "14:00Z, \"status\"\n\nNexus message from rowan (id nx-42)\nSent: 2026-12-08T14:00:00Z\n\nack")
        with self.driver("antigravity") as (p, home):
            (home / "any-prompt").touch()
            (home / "prompt-errors.json").write_text(json.dumps({
                "response": {"error": {"code": -32603, "message": err_msg}},
            }))
            events = self._send_and_collect(p, 1, prompt, peer=True)
            self.assertFalse(any(e["kind"] == "error" for e in events), events)
            self.assertEqual(events[-1]["outcome"], "ok", events)
            # The same words with no peer mark read as a person's prompt that said nothing: still the harness error.
            events = self._send_and_collect(p, 2, prompt)
            self.assertEqual([e["code"] for e in events if e["kind"] == "error"], ["harness"], events)
            self.assertEqual(events[-1]["outcome"], "error", events)

    def test_a_new_antigravity_host_says_the_restart_notice_is_not_one(self):
        # agy tells the AI its subagents and background tasks were stopped by a server restart whenever it loads the
        # conversation into a new process. Parked between turns that end well, its host still ends at a failed or
        # stopped turn, and the next turn loads the conversation again: the driver's prompt then says there was no
        # restart and what ended the old process (backends.reload_note; models/RpcChildAgents.tla NoFalseNotice).
        with self.driver("antigravity") as (p, home):
            self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
            self.assertEqual(self.prompts_given(home), "Example?")
            (home / "prompt-errors.json").write_text(json.dumps({"response": {"error": {"code": -32603,
                                                                                       "message": "boom"}}}))
            self.assertEqual(self.reply(p, 2)[-1]["outcome"], "error")
            (home / "prompt-errors.json").unlink()
            self.assertEqual(self.reply(p, 3)[-1]["outcome"], "ok")
            text = self.prompts_given(home)
            self.assertTrue(text.startswith("(nexus: if Antigravity told you just now that your subagents and "
                                            "background tasks were stopped due to a server restart, there was no "
                                            "restart. nexus started Antigravity again for this conversation because "
                                            + driver.ENDED_FAILED + ";"), text)
            self.assertTrue(text.endswith("\n\nExample?"), text)
            methods = (home / "methods.log").read_text().splitlines()
            self.assertEqual([m for m in methods if m in {"session/new", "session/load"}],
                             ["session/new", "session/load"], methods)
            # The next turn runs on the parked host: no load, no notice, no note.
            self.assertEqual(self.reply(p, 4)[-1]["outcome"], "ok")
            self.assertEqual(self.prompts_given(home), "Example?")

    def test_the_first_antigravity_host_of_a_driver_follows_a_real_restart_and_has_no_note(self):
        # A driver started again (the server's restart, or this AI's driver's) loads the conversation into a new
        # process, and agy's notice is true then: the driver adds nothing.
        with self.driver("antigravity", "--resume", "provider-session") as (p, home):
            self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
            self.assertEqual(self.prompts_given(home), "Example?")
            self.assertIn("session/load", (home / "methods.log").read_text().splitlines())

    def test_no_other_harness_is_given_a_restart_note(self):
        # Codex, Grok and Muse say nothing of a restart on a new host (their own notices, checked against signed-in
        # harnesses by drivers/rpc/live_restart_notice.py), so a new host after a failed turn gets the prompt as the
        # server wrote it.
        for harness in ("codex", "grok", "muse"):
            with self.subTest(harness=harness), self.driver(harness) as (p, home):
                self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
                (home / "prompt-errors.json").write_text(json.dumps({"response": {"error": {"code": -32603,
                                                                                           "message": "boom"}}}))
                self.assertEqual(self.reply(p, 2)[-1]["outcome"], "error")
                (home / "prompt-errors.json").unlink()
                self.assertEqual(self.reply(p, 3)[-1]["outcome"], "ok")
                self.assertEqual(self.prompts_given(home), "Example?")

    def test_a_muse_child_closed_at_a_host_start_is_told_why_its_host_stopped(self):
        # Muse keeps a child whose host stopped under it, and the driver closes it at the next host's start
        # (backends.muse_sweep) with a reason the AI reads: a restart only when there was one (the driver's first host),
        # else what ended the host in this driver's life.
        with self.driver("muse") as (p, home):
            (home / "muse-roster.json").write_text(json.dumps([{"subagentId": "subagent-1",
                                                                 "controlStatus": "running"}]))
            self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
            (home / "prompt-errors.json").write_text(json.dumps({"response": {"error": {"code": -32603,
                                                                                       "message": "boom"}}}))
            self.assertEqual(self.reply(p, 2)[-1]["outcome"], "error")
            (home / "prompt-errors.json").unlink()
            self.assertEqual(self.reply(p, 3)[-1]["outcome"], "ok")
            reasons = [json.loads(line) for line in (home / "close-reasons.jsonl").read_text().splitlines()]
            self.assertIn("(nexus or this AI's driver was started again)", reasons[0])
            self.assertIn(f"(nexus ended it because {driver.ENDED_FAILED})", reasons[-1])
            self.assertTrue(all("a restart" not in r for r in reasons), reasons)

    def test_temporary_provider_failure_keeps_enrollment(self):
        with self.driver("codex") as (p, home):
            (home / "temporary-auth-error").touch()
            events = self.reply(p, 1)
            self.assertEqual(events[-2]["code"], "harness")
            self.assertTrue((home / account_runtime.RECEIPT).exists())
            self.assertFalse((home / "sent").exists())
            (home / "temporary-auth-error").unlink()
            self.assertEqual(self.reply(p, 2)[-1]["outcome"], "ok")

    def test_turn_failure_routes_only_on_confirmed_exhaustion(self):
        cases = {
            "codex": (
                ({"codexErrorInfo": "usageLimitExceeded"}, "usage-limit"),
                ({"codexErrorInfo": "rateLimitExceeded", "message": "Usage limit reached"}, "rate-limit"),
                ({"codexErrorInfo": "sessionBudgetExceeded"}, "harness"),
            ),
            "grok": (
                ({"kind": "usage_pool_exhausted"}, "usage-limit"),
                ({"kind": "global_rate_limit"}, "rate-limit"),
                ({"kind": "concurrency_limit"}, "rate-limit"),
            ),
            "antigravity": (
                ({"reason": "QUOTA_EXHAUSTED", "message": "Out of credits."}, "usage-limit"),
                ({"reason": "QUOTA_EXHAUSTED", "message": "You have exhausted your quota on this model."}, "harness"),
                ({"reason": "QUOTA_EXHAUSTED"}, "harness"),
            ),
            "muse": (
                ({"quota": {"limitKind": "tierLimit"}}, "usage-limit"),
                ({"message": "step limit reached", "retryable": True}, "harness"),
            ),
        }
        for provider, details in cases.items():
            with self.driver(provider) as (p, home):
                for turn, (detail, wanted) in enumerate(details, start=1):
                    with self.subTest(provider=provider, detail=detail):
                        error = {"code": -32000, "data": detail}
                        (home / "prompt-errors.json").write_text(json.dumps({"response": {"error": error}}))
                        events = self.reply(p, turn)
                        self.assertEqual(events[-2]["code"], wanted, events)
                        self.assertEqual(events[-1]["outcome"], "error")
                        self.assertTrue((home / account_runtime.RECEIPT).exists())

    def test_codex_toolbox_failure_reaches_the_tab_even_when_turn_start_never_answers(self):
        event = {"method": "mcpServer/startupStatus/updated", "params": {
            "threadId": "provider-session", "name": "nexus", "status": "failed", "error": "tools/list failed"}}
        with self.driver("codex") as (p, home):
            (home / "prompt-errors.json").write_text(json.dumps({"events": [event]}))
            reply = self.reply(p, 1)
            self.assertEqual(reply[-1]["outcome"], "error", reply)
            self.assertEqual(reply[-2]["code"], "harness", reply)
            self.assertIn("tools/list failed", reply[-2]["cause"])
            self.assertIn("nexus tool server", reply[-2]["fix"])
            self.assertFalse([e for e in reply if e["kind"] == "text"], reply)

    def test_antigravity_toolbox_refusal_fails_the_turn_loudly(self):
        # agy 1.5.16 refused Emma's whole toolbox on 2026-11-30 (a lookahead in nexus_sprint's schema): it answered
        # each prompt with its agent executor error as reply text, and a held prompt hung her with nothing shown.
        # The driver fails the turn naming the tool, never shows the error as her words, and does not wait on agy.
        said = ('agent executor error: building toolbox: tool "mcp_nexus_project_nexus_sprint" advertises an invalid '
                'parameter schema: "schema://tool-parameters.json#" is not valid against metaschema\n'
                "    - at '/properties/action/pattern': '^(?!x)' is not valid regex: error parsing regexp: invalid or "
                "unsupported Perl syntax: `(?!`")
        chunks = [said[:9], said[9:40], said[40:]]
        events = [{"method": "session/update", "params": {"sessionId": "provider-session", "update": {
            "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": c}}}} for c in chunks]
        for held in (False, True):
            with self.subTest(held=held), self.driver("antigravity") as (p, home):
                fault = {"events": events}
                if not held:
                    fault["response"] = {"result": {"stopReason": "end_turn"}}
                (home / "prompt-errors.json").write_text(json.dumps(fault))
                reply = self.reply(p, 1)
                self.assertEqual(reply[-1]["outcome"], "error", reply)
                self.assertEqual(reply[-2]["code"], "harness", reply)
                self.assertIn("Antigravity failed the turn: it refused the nexus tool nexus_sprint", reply[-2]["cause"])
                self.assertIn("unsupported Perl syntax", reply[-2]["cause"])
                self.assertFalse([e for e in reply if e["kind"] == "text"], reply)
        # Words that only begin like the error are the AI's own and are shown whole.
        with self.driver("antigravity") as (p, home):
            words = [{"method": "session/update", "params": {"sessionId": "provider-session", "update": {
                "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": c}}}}
                     for c in ("agent ", "executor is fine")]
            (home / "prompt-errors.json").write_text(json.dumps(
                {"events": words, "response": {"result": {"stopReason": "end_turn"}}}))
            reply = self.reply(p, 1)
            self.assertEqual(reply[-1]["outcome"], "ok", reply)
            self.assertEqual("".join(e["delta"] for e in reply if e["kind"] == "text"), "agent executor is fine")

    def test_out_of_credits_resets_at_only_as_the_harness_said(self):
        # Glenn, 2026-11-30: "if you can show something nice as well in the bubble like "Resets at <date and time>"",
        # and 2026-12-01: "Aurora is out of credits. I'd love to see when she resets!" A usage limit carries the reset
        # time its harness said: in the failure itself (Muse's quota.resetsAtMs), in the usage the turn read (Codex's
        # rate-limit windows, Muse's usage windows, Grok's billing period), and none is ever made up.
        limits = {"method": "account/rateLimits/updated", "params": {"rateLimits": {
            "primary": {"windowDurationMins": 300, "usedPercent": 100, "resetsAt": 1796090400},
            "secondary": {"windowDurationMins": 10080, "usedPercent": 64, "resetsAt": 1796500000}}}}
        failed = {"method": "turn/completed", "params": {"threadId": "provider-session", "turn": {"id": "t",
                  "status": "failed", "error": {"codexErrorInfo": "usageLimitExceeded"}}}}
        cases = (([limits, failed], 1796090400), ([failed], None))
        for events, resets in cases:
            with self.subTest(resets=resets), self.driver("codex") as (p, home):
                (home / "prompt-errors.json").write_text(json.dumps({"events": events,
                                                                      "response": {"result": {"turn": {"id": "t"}}}}))
                reply = self.reply(p, 1)
                self.assertEqual(reply[-1]["outcome"], "error")
                self.assertEqual(reply[-2]["code"], "usage-limit", reply)
                self.assertEqual(reply[-2].get("resets_at"), resets, reply)
        muse_said = {"quota": {"limitKind": "tierLimit", "resetsAtMs": 1796090400123}}
        for provider, detail, resets in (
                ("grok", {"kind": "usage_pool_exhausted"}, None),
                ("antigravity", {"reason": "QUOTA_EXHAUSTED", "message": "Out of credits."}, None),
                ("muse", {"quota": {"limitKind": "tierLimit"}}, None),
                ("muse", muse_said, 1796090400),
                ("muse", {"quota": {"limitKind": "tierLimit", "resetsAtMs": "soon"}}, None),
                ("muse", {"quota": {"limitKind": "tierLimit", "resetsAtMs": -5}}, None)):
            with self.subTest(provider=provider, detail=detail), self.driver(provider) as (p, home):
                error = {"code": -32000, "data": detail}
                (home / "prompt-errors.json").write_text(json.dumps({"response": {"error": error}}))
                reply = self.reply(p, 1)
                self.assertEqual(reply[-2]["code"], "usage-limit", reply)
                self.assertEqual(reply[-2].get("resets_at"), resets, reply)
        # Muse's failure as the turn's end says it too (TurnError.quota).
        with self.driver("muse") as (p, home):
            ended = {"method": "turn/completed", "params": {"sessionId": "provider-session", "turnId": "t",
                                                            "terminal": "failed", "error": muse_said}}
            (home / "prompt-errors.json").write_text(json.dumps({"events": [ended],
                                                                  "response": {"result": {"turnId": "t"}}}))
            reply = self.reply(p, 1)
            self.assertEqual(reply[-2]["code"], "usage-limit", reply)
            self.assertEqual(reply[-2].get("resets_at"), 1796090400, reply)

    def test_out_of_credits_reset_from_the_usage_the_turn_read(self):
        # Muse's usage at the turn's start (usage/refresh) with its weekly window used up; Grok's billing at the
        # session's start with the period used up: the window's reset, or the period's end, is the reset time.
        weekly = {"usage": {"window": {"usedPercent": 40, "windowDurationMins": 300, "resetsAtMs": 1796000000000},
                            "weekly": {"usedPercent": 112, "resetsAtMs": 1796090400000}}}
        grok = {"subscription_tier": "SuperGrok", "on_demand_enabled": False,
                "config": {"creditUsagePercent": 100, "currentPeriod": {"start": "2026-11-30T00:00:00Z",
                                                                         "end": "2026-12-07T00:00:00Z"}}}
        for provider, answers, detail, resets in (
                ("muse", {"usage/refresh": weekly}, {"quota": {"limitKind": "tierLimit"}}, 1796090400),
                ("grok", {"_x.ai/billing": grok}, {"kind": "usage_pool_exhausted"}, 1796601600)):
            with self.subTest(provider=provider), self.driver(provider) as (p, home):
                (home / "usage-answers.json").write_text(json.dumps(answers))
                (home / "prompt-errors.json").write_text(json.dumps({"response": {"error": {"code": -32000,
                                                                                             "data": detail}}}))
                reply = self.reply(p, 1)
                self.assertEqual(reply[-2]["code"], "usage-limit", reply)
                self.assertEqual(reply[-2].get("resets_at"), resets, reply)

    def test_out_of_credits_queries_the_usage_read_once(self):
        # Glenn, 2026-12-01: "You can add a load if you have something you can QUERY to get it (once)". A limit whose
        # failure and turn gave no reset time asks the harness's usage read once; the next limit, still out, asks
        # nothing; a turn answered with no error lets the next limit ask once again. Antigravity has no such read.
        used_up = {
            "muse": ("usage/read", {"usage/refresh": {"usage": {"weekly": {"usedPercent": 50}}},
                                    "usage/read": {"usage": {"weekly": {"usedPercent": 100,
                                                                        "resetsAtMs": 1796090400000}}}},
                     {"quota": {"limitKind": "tierLimit"}}),
            "codex": ("account/rateLimits/read", {"account/rateLimits/read": {"rateLimits": {
                "primary": {"windowDurationMins": 300, "usedPercent": 100, "resetsAt": 1796090400}}}},
                {"codexErrorInfo": "usageLimitExceeded"}),
            "grok": ("_x.ai/billing", None, {"kind": "usage_pool_exhausted"}),
            "antigravity": (None, None, {"reason": "QUOTA_EXHAUSTED", "message": "Out of credits."}),
        }
        for provider, (method, answers, detail) in used_up.items():
            with self.subTest(provider=provider), self.driver(provider) as (p, home):
                fault = json.dumps({"response": {"error": {"code": -32000, "data": detail}}})

                def asked():
                    log = home / "methods.log"
                    return log.read_text().split().count(method) if method and log.exists() else 0

                if answers:
                    (home / "usage-answers.json").write_text(json.dumps(answers))
                (home / "prompt-errors.json").write_text(fault)
                before = asked()
                reply = self.reply(p, 1)
                self.assertEqual(reply[-2]["code"], "usage-limit", reply)
                first = asked()
                if provider == "antigravity":
                    self.assertNotIn("resets_at", reply[-2])
                    continue
                # Codex's rate limits and Grok's billing are read at every turn's start (Muse's usage came with
                # usage/refresh); the query is one more read, made only when no reset time was known. Codex's start
                # read already said it, so Codex queries nothing; Grok's billing period is not used up, so it says none.
                start, query = {"muse": (0, 1), "codex": (1, 0), "grok": (1, 1)}[provider]
                self.assertEqual(first - before, start + query, (home / "methods.log").read_text())
                self.assertEqual(reply[-2].get("resets_at"), None if provider == "grok" else 1796090400, reply)
                reply = self.reply(p, 2)
                self.assertEqual(reply[-2]["code"], "usage-limit", reply)
                second = asked()
                self.assertEqual(second - first, start, "the second limit, still out, queried again")
                (home / "prompt-errors.json").unlink()
                self.assertEqual(self.reply(p, 3)[-1]["outcome"], "ok")
                third = asked()
                (home / "prompt-errors.json").write_text(fault)
                self.reply(p, 4)
                self.assertEqual(asked() - third, start + query, "a limit after credits came back asked nothing")

    def test_grok_internal_error_with_used_up_billing_is_out_of_credits(self):
        # johnny, 2026-12-05 from 17:18Z: grok 1.0.100 refused every prompt with only "Internal error", and nexus showed
        # a red cursor where Glenn wanted "Out of credits" with the account's email and when it comes back. Grok's own
        # billing decides: used up (and no on-demand billing) is out of credits, its period's end the reset time; a
        # billing that says otherwise leaves the refusal as it was. The read this turn's start made counts; else one
        # query, once until a turn is answered with no error. The refusal's data reaches the log, redacted.
        fault = json.dumps({"response": {"error": {"code": -32603, "message": "Internal error", "data": {
            "detail": "credits for person@example.com via token sk-abcdefghijklmnopqrstuvwxyz0123456789"}}}})
        used_up = {"config": {"creditUsagePercent": 100, "currentPeriod": {"start": "2026-11-30T00:00:00Z",
                                                                             "end": "2026-12-07T00:00:00Z"}}}
        end = 1796601600   # 2026-12-07T00:00:00Z
        cases = (
            ("used up", used_up, "usage-limit", end),
            ("on-demand billing", {**used_up, "on_demand_enabled": True}, "harness", None),
            ("credits left", None, "harness", None),
            ("no reading", {"config": {}}, "harness", None),
        )
        for name, billing, code, resets in cases:
            with self.subTest(case=name), self.driver("grok") as (p, home):
                if billing is not None:
                    (home / "usage-answers.json").write_text(json.dumps({"_x.ai/billing": billing}))
                (home / "prompt-errors.json").write_text(fault)

                def billed():
                    log = home / "methods.log"
                    return log.read_text().split().count("_x.ai/billing") if log.exists() else 0

                reply = self.reply(p, 1)
                self.assertEqual(reply[-2]["code"], code, reply)
                self.assertEqual(reply[-2].get("resets_at"), resets, reply)
                first = billed()
                # The turn's start read it; used up said so at once, and anything else asked once more.
                self.assertEqual(first, 1 if code == "usage-limit" else 2, (home / "methods.log").read_text())
                reply = self.reply(p, 2)
                self.assertEqual(reply[-2]["code"], code, reply)
                self.assertEqual(billed() - first, 1, "a second refusal queried the billing again")
                p.stdin.close()
                p.wait(timeout=10)
                log = p.stderr.read()
                self.assertIn("session/prompt refused: code -32603, The harness refused session/prompt: Internal "
                              "error; data", log)
                self.assertIn("[email]", log)
                self.assertIn("[redacted]", log)
                self.assertNotIn("person@example.com", log)
                self.assertNotIn("sk-abcdefghijklmnopqrstuvwxyz0123456789", log)

    def test_acp_transcript_and_success_message_cannot_request_rotation(self):
        for provider in ("antigravity", "grok"):
            with self.subTest(provider=provider), self.driver(provider) as (p, home):
                message = "Out of credits."
                events = [{"method": "session/update", "params": {
                    "sessionId": "provider-session",
                    "update": {"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": message}},
                }}]
                result = {"stopReason": "end_turn", "_meta": {"message": message}}
                (home / "prompt-errors.json").write_text(json.dumps({"events": events, "response": {"result": result}}))
                reply = self.reply(p, 1)
                self.assertEqual(reply[-1]["outcome"], "ok")
                self.assertEqual([e["delta"] for e in reply if e["kind"] == "text"], [message])

    def test_codex_network_permission_failure_keeps_the_account(self):
        with self.driver("codex") as (p, home):
            message = "Fatal error: application network permission was revoked"
            failure = {"codexErrorInfo": "other", "message": message}
            for number, thread in enumerate(("provider-session", "provider-session", "another-thread"), 1):
                completed = {"id": "t", "status": "failed"}
                events = []
                if number == 1:
                    completed["error"] = failure
                else:
                    events.append({"method": "error", "params": {"threadId": thread, "turnId": "t",
                                                                 "willRetry": False, "error": failure}})
                events.append({"method": "turn/completed", "params": {"threadId": "provider-session",
                                                                      "turn": completed}})
                (home / "prompt-errors.json").write_text(json.dumps(
                    {"events": events, "response": {"result": {"turn": {"id": "t"}}}}))
                reply = self.reply(p, number)
                self.assertEqual(reply[-1]["outcome"], "error")
                self.assertEqual(reply[-2]["code"], "harness")
                self.assertEqual("network permission" in reply[-2]["cause"], number <= 2)
                self.assertEqual("provider's access" in reply[-2]["fix"], number <= 2)

    def test_grok_cancel_after_a_refused_tool_ends_the_turn_not_the_session(self):
        """Grok 4.7 cancels its whole prompt (stopReason "cancelled") when nexus refuses one call to a tool it does not
        serve (Johnny, 2026-12-15 14:49Z: nexus_project__nexus_board). That turn ends as completed, saying which tool
        was refused and why, and the session stays up; a cancel with no refusal of the driver's in the same turn, a
        sub-agent's refusal, and a harness that dies keep the failure they had."""
        def ask(tool, child=False):
            meta = {"x.ai/tool": {"name": "use_tool"}}
            if child:
                meta["x.ai/requestingSessionId"] = "child-session"
            return {"sessionId": "provider-session", "options": [
                        {"optionId": "allow", "kind": "allow_once", "name": "Allow"},
                        {"optionId": "reject", "kind": "reject_once", "name": "Reject"}],
                    "toolCall": {"toolCallId": "call-1", "_meta": meta,
                                 "rawInput": {"variant": "UseTool", "tool_name": tool, "arguments": {}}}}

        cancelled = {"result": {"stopReason": "cancelled"}}
        board = "nexus_project__nexus_board"
        # If the parent kept working, its eventual cancellation has no known
        # connection to the earlier refusal. Do not convert it into success.
        for update in ({"sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": "continued"}},
                       {"sessionUpdate": "tool_call", "toolCallId": "new-call", "title": "later work"}):
            with self.subTest(activity=update["sessionUpdate"]), self.driver("grok") as (p, home):
                (home / "prompt-errors.json").write_text(json.dumps({
                    "permissions": [ask(board)], "response": cancelled,
                    "after_permission": [{"method": "session/update", "params": {
                        "sessionId": "provider-session", "update": update}}]}))
                events = self.reply(p, 1)
                self.assertEqual(events[-1]["outcome"], "error", events)
                self.assertEqual(events[-2]["cause"], "The ACP harness ended the turn before completion.")

        # Exercise the native ACP path, independent of nexus_child_batch. The same
        # host must still be reading all 64 child results after the prompt ends.
        def child_event(kind, number):
            method, params = GrokAgentCount.note(kind, f"worker-{number}", session="provider-session")
            if kind == "subagent_finished":
                params["update"]["output"] = f"result-{number}"
            return {"method": method, "params": params}

        with self.driver("grok") as (p, home):
            deadline = threading.Timer(20, p.kill)
            deadline.start()
            try:
                (home / "prompt-errors.json").write_text(json.dumps({
                    "events": [child_event("subagent_spawned", i) for i in range(64)],
                    "permissions": [ask(board)], "response": cancelled,
                    "after_response": [child_event("subagent_finished", i) for i in range(64)] + [
                        {"method": "_x.ai/queue/changed", "params": {
                            "sessionId": "provider-session", "runningPromptId": "subagent-results"}}]}))
                events = self.reply(p, 1)
                self.assertEqual(events[-1]["outcome"], "ok", events)
                self.assertEqual([e["count"] for e in events if e["kind"] == "child-agents"], list(range(1, 65)))
                for remaining in reversed(range(64)):
                    self.assertEqual(self.read(p), {"kind": "child-agents", "count": remaining})
                wake = self.read(p)
                self.assertEqual(wake["kind"], "wake")
                self.assertEqual(wake["prompt"], backends.woke([f"worker-{i}: result-{i}" for i in range(64)]))
                self.assertEqual((home / "methods.log").read_text().split().count("session/prompt"), 1)
            finally:
                deadline.cancel()
                deadline.join()

        with self.driver("grok") as (p, home):
            def turn(number, scenario):
                (home / "prompt-errors.json").write_text(json.dumps(scenario))
                return self.reply(p, number)

            # The refusal, then the cancel: a completed turn naming the tool, no error, the refusal itself kept.
            events = turn(1, {"permissions": [ask(board)], "response": cancelled})
            self.assertEqual(events[-1]["outcome"], "ok", events)
            self.assertEqual([e for e in events if e["kind"] == "error"], [])
            said = "".join(e["delta"] for e in events if e["kind"] == "text")
            self.assertEqual(said, f"The turn ended after nexus refused tool {board}: not a tool nexus serves to "
                                   "this session.")
            answers = [json.loads(line) for line in (home / "permission-answers.jsonl").read_text().splitlines()]
            self.assertEqual(answers, [{"jsonrpc": "2.0", "id": "perm-1",
                                        "result": {"outcome": {"outcome": "selected", "optionId": "reject"}}}])
            # The session is up: the next turn runs on it as any other.
            (home / "prompt-errors.json").unlink()
            self.assertEqual(self.reply(p, 2)[-1]["outcome"], "ok")
            # A cancel with no refusal in its own turn (the one before had one) fails as it did.
            events = turn(3, {"response": cancelled})
            self.assertEqual(events[-1]["outcome"], "error", events)
            self.assertEqual((events[-2]["code"], events[-2]["cause"]),
                             ("harness", "The ACP harness ended the turn before completion."))
            # A sub-agent's refused call ends that sub-agent's turn, never its parent's: the parent's cancel fails.
            events = turn(4, {"permissions": [ask(board, child=True)], "response": cancelled})
            self.assertEqual(events[-1]["outcome"], "error", events)
            self.assertEqual(events[-2]["cause"], "The ACP harness ended the turn before completion.")
            # The harness dies after the refusal: a driver failure, as before, never a completed turn.
            events = turn(5, {"permissions": [ask(board)], "exit": 3})
            self.assertEqual(events[-1]["outcome"], "error", events)
            self.assertEqual(events[-2]["kind"], "error")
            self.assertNotIn("refused tool", events[-2]["cause"])
            self.assertEqual([e for e in events if e["kind"] == "text"], [])
            p.stdin.close()
            p.wait(timeout=10)
            log = p.stderr.read()
            self.assertEqual(log.count(f"nexus-rpc-driver: refused {board}: not a tool"), 2, log)
            self.assertEqual(log.count(f"nexus-rpc-driver: refused {board} for a sub-agent: not a tool"), 1, log)
            self.assertEqual(log.count(f"grok turn 1: cancelled after nexus refused {board}"), 1, log)

    def test_provider_terminal_quota_and_unrelated_errors(self):
        for provider in ("codex", "muse", "grok"):
            with self.subTest(provider=provider), self.driver(provider) as (p, home):
                for turn in range(1, 3):
                    sid = "provider-session"
                    event_session = sid if turn == 1 else "unrelated-session"
                    if provider == "codex":
                        response = {"turn": {"id": "t"}}
                        events = [
                            {"method": "error", "params": {"threadId": event_session, "turnId": "t", "willRetry": False,
                                                          "error": {"codexErrorInfo": "usageLimitExceeded"}}},
                            {"method": "turn/completed", "params": {"threadId": sid, "turn": {"id": "t", "status": "failed"}}},
                        ]
                    elif provider == "muse":
                        response = {"turnId": "t"}
                        events = [
                            {"method": "turn/completed", "params": {"sessionId": event_session, "turnId": "t", "terminal": "failed",
                                                                   "error": {"quota": {"limitKind": "tierLimit"}}}},
                            {"method": "turn/completed", "params": {"sessionId": sid, "turnId": "t", "terminal": "failed"}},
                        ]
                    else:
                        response = {"stopReason": "cancelled"}
                        events = [{"method": "_x.ai/session/prompt_complete",
                                   "params": {"sessionId": event_session, "errorKind": "usage_limit_reached"}}]
                    (home / "prompt-errors.json").write_text(json.dumps({"events": events, "response": {"result": response}}))
                    reply = self.reply(p, turn)
                    self.assertEqual(reply[-1]["outcome"], "error")
                    self.assertEqual(reply[-2]["code"], "usage-limit" if turn == 1 else "harness")

    def test_antigravity_checks_selection_before_prompt(self):
        for fault in ("revert-once", "revert-always", "ignore-effort"):
            with self.subTest(fault=fault), self.driver(
                    "antigravity", "--model", "gemini-4-neon", "--effort", "medium") as (p, account):
                (account / fault).touch()
                events = self.reply(p, 1)
                calls = [json.loads(line) for line in (account / "config-calls.jsonl").read_text().splitlines()]
                prompts = [call for call in calls if "prompt" in call]
                if fault == "revert-once":
                    self.assertEqual(prompts, [{"prompt": "gemini-4-neon", "effort": "medium"}])
                    self.assertEqual(events[-1]["outcome"], "ok", events)
                else:
                    self.assertEqual(prompts, [])
                    self.assertEqual(events[-1]["outcome"], "error", events)
                    self.assertIn("gemini-4-neon", events[-2]["cause"])
                    self.assertIn("high", events[-2]["cause"])
                self.assertEqual(sum("thought_level" in call for call in calls), 2)

    def test_antigravity_reports_and_applies_effort_per_model(self):
        def calls(account):
            # None at all for a setting refused on a parked host before anything is sent (driver.PARKS).
            path = account / "config-calls.jsonl"
            lines = path.read_text().splitlines() if path.exists() else []
            path.unlink(missing_ok=True)
            return [json.loads(line) for line in lines]

        with self.driver("antigravity", "--model", "gemini-4-carbon", "--effort", "high") as (p, account):
            events = self.reply(p, 1)
            self.assertEqual(events[-1]["outcome"], "ok", events)
            catalog = json.loads((account.parents[2] / "catalogs/antigravity.json").read_text())
            self.assertEqual(catalog["models"], {"gemini-4-neon": ["low", "medium", "high", "xhigh"],
                                                 "gemini-4-carbon": ["low", "medium", "high"],
                                                 "gemini-pro-orchestrator": []})
            self.assertEqual(calls(account), [
                {"on": "gemini-4-neon", "model": "gemini-4-carbon"},
                {"on": "gemini-4-carbon", "model": "gemini-pro-orchestrator"},
                {"on": "gemini-pro-orchestrator", "model": "gemini-4-neon"},
                {"on": "gemini-4-neon", "model": "gemini-4-carbon"},
                {"on": "gemini-4-carbon", "thought_level": "high"},
                {"prompt": "gemini-4-carbon", "effort": "high"},
            ])
            # An effort the model does not have, and a model with no effort levels, are refused before the prompt.
            for turn, model, effort in ((2, "gemini-4-carbon", "xhigh"), (3, "gemini-pro-orchestrator", "high")):
                self.send(p, "settings", model=model, effort=effort)
                events = self.reply(p, turn)
                self.assertEqual([e["code"] for e in events if e["kind"] == "error"], ["other"], events)
                self.assertIn(model, events[-2]["cause"])
                self.assertNotIn({"prompt": model, "effort": effort}, calls(account))
            self.send(p, "settings", model="gemini-4-neon", effort="xhigh")
            self.assertEqual(self.reply(p, 4)[-1]["outcome"], "ok")
            self.assertEqual(calls(account)[-2:], [{"on": "gemini-4-neon", "thought_level": "xhigh"},
                                                   {"prompt": "gemini-4-neon", "effort": "xhigh"}])
        with self.driver("antigravity", "--model", "gemini-pro-orchestrator") as (p, account):
            self.assertEqual(self.reply(p, 1)[-1]["outcome"], "ok")
            self.assertEqual(calls(account)[-1], {"prompt": "gemini-pro-orchestrator", "effort": None})

    def test_two_accounts_of_same_provider(self):
        for provider in HARNESSES:
            with self.subTest(provider=provider), tempfile.TemporaryDirectory() as root:
                with self.driver(provider, root=root) as (first, first_home):
                    with self.driver(provider, root=root, name="second") as (second, second_home):
                        first_events = self.reply(first, 1)
                        self.assertEqual(first_events[-1]["outcome"], "ok", first_events)
                        self.assertTrue((first_home / "sent").exists())
                        self.assertFalse((second_home / "sent").exists())
                        second_events = self.reply(second, 1)
                        self.assertEqual(second_events[-1]["outcome"], "ok", second_events)
                        self.assertIn("provider-second-session", [e.get("id") for e in second_events])
                        (first_home / ".nexus-enrolled").unlink()
                        self.assertEqual(self.reply(first, 2)[-2]["code"], "no-credential")
                        self.assertEqual(self.reply(second, 2)[-1]["outcome"], "ok")

    def test_protocol_refusals(self):
        for message in (
            {"kind": "send", "turn": 1},
            {"kind": "stop", "turn": 0},
            {"kind": "settings", "effort": 2},
            {"kind": "server", "features": [True]},
            # A session in the AI's own Cairn store needs the Cairn helper, a plain name and an absolute previous store.
            {"kind": "server", "features": [], "cairnSession": "nexus-1"},
            {"kind": "server", "features": [], "cairn": "/c", "cairnStore": "/s", "cairnSession": "../x"},
            {"kind": "server", "features": [], "cairn": "/c", "cairnStore": "/s", "cairnSession": "nexus-1",
             "cairnPrevious": "relative"},
            {"kind": "server", "features": ["house"], "source": "relative/source"},
            {"kind": "server", "features": [], "source": "/b/source", "build": 7},
        ):
            with self.subTest(message=message), self.driver("codex") as (p, account):
                p.stdin.write(json.dumps(message) + "\n")
                p.stdin.flush()
                self.assertEqual(self.read(p)["code"], "protocol")
                self.assertEqual(p.wait(timeout=3), 1)
                self.assertFalse((account / "sent").exists())

    def test_stop_and_continue(self):
        for h in HARNESSES:
            with self.subTest(h=h), self.driver(h) as (p, _):
                self.send(p, "send", turn=1, prompt="hold")
                while (event := self.read(p))["kind"] != "session":
                    self.assertNotIn(event["kind"], {"done", "error"}, event)
                self.send(p, "stop", turn=1)
                while (event := self.read(p))["kind"] != "done":
                    pass
                self.assertEqual(event["outcome"], "stopped")
                self.assertEqual(self.reply(p, 2)[-1]["outcome"], "ok")

    def test_context_survives_a_stop(self):
        # Glenn, 2026-12-10: "It means stop everything. The only thing not done is clearing the context." The server ends
        # the stopped driver (Supervisor::retire after the blank slate) and starts a fresh one with --resume of the
        # session the stopped one reported. Each harness's fresh process reopens that session by its own resume
        # (Codex thread/resume, Grok and Antigravity session/load, Muse session/resume), the history it gives back holds
        # the earlier turn, and the first prompt after the stop is answered there.
        reopen = {"codex": "thread/resume", "grok": "session/load", "antigravity": "session/load", "muse": "session/resume"}
        for h in HARNESSES:
            with self.subTest(h=h), tempfile.TemporaryDirectory() as root:
                with self.driver(h, root=root) as (p, home):
                    self.send(p, "send", turn=1, prompt="hold")
                    while (event := self.read(p))["kind"] != "session":
                        self.assertNotIn(event["kind"], {"done", "error"}, event)
                    session = event["id"]
                    deadline = time.monotonic() + 10      # the harness has taken the prompt in: the turn is under way
                    while not (home / "sent").exists() and time.monotonic() < deadline:
                        time.sleep(0.01)
                    self.assertTrue((home / "sent").exists())
                    self.send(p, "stop", turn=1)
                    while (event := self.read(p))["kind"] != "done":
                        pass
                    self.assertEqual(event["outcome"], "stopped")
                with self.driver(h, "--resume", session, root=root) as (p, home):
                    self.assertEqual(self.reply(p, 2)[-1]["outcome"], "ok")
                    resumes = [json.loads(line) for line in (home / "resumes.jsonl").read_text().splitlines()]
                    reopened = [r for r in resumes if r["id"] == session]
                    self.assertTrue(reopened, resumes)
                    self.assertEqual(reopened[-1]["method"], reopen[h])
                    self.assertIn("hold", reopened[-1]["history"])
                    prompts = [json.loads(line)["prompt"] for line in (home / "transcript.jsonl").read_text().splitlines()]
                    self.assertEqual(prompts[-1], "Example?")

    def test_stop_ends_a_tool_command_in_its_own_group(self):
        # The failure this guards: a stop ended the turn, but a shell command the harness ran in a process group of
        # its own (as Codex runs one) went on after the harness was killed.
        for h in HARNESSES:
            with self.subTest(h=h), self.driver(h) as (p, account):
                self.send(p, "send", turn=1, prompt="hold-tool")
                marker = account / "tool-pid"
                while (event := self.read(p))["kind"] != "session":
                    self.assertNotIn(event["kind"], {"done", "error"}, event)
                for _ in range(500):
                    if marker.exists() and marker.read_text():
                        break
                    time.sleep(0.01)
                tool = int(marker.read_text())
                try:
                    self.send(p, "stop", turn=1)
                    # Before the fix the driver never wrote its done: it waited on the harness's output, which the
                    # orphaned tool held open. The wait is bounded so that the failure is a failure, not a hang.
                    done = []
                    reader = threading.Thread(target=lambda: done.append(
                        next(e for e in iter(lambda: self.read(p), None) if e["kind"] == "done")), daemon=True)
                    reader.start()
                    reader.join(20)
                    if not done:
                        p.kill()
                        self.fail(f"no done within 20 s of the stop: the tool command {tool} held the turn open")
                    self.assertEqual(done[0]["outcome"], "stopped")
                    # The driver kills the tool before its done: by then the process is gone or a zombie waiting for
                    # init to reap it.
                    self.assertFalse(alive(tool), f"the tool command {tool} outlived the stopped turn")
                finally:
                    if alive(tool):
                        os.kill(tool, 9)

    def test_process_tree_follows_children_across_groups(self):
        table = [(10, 1, 10), (11, 10, 10), (12, 11, 12), (13, 12, 12), (20, 1, 20), (21, 20, 20)]
        self.assertEqual(driver.process_tree(table, 10), {11: 10, 12: 12, 13: 12})
        self.assertEqual(driver.process_tree(table, 13), {})
        self.assertEqual(driver.process_tree([(5, 5, 5)], 5), {})

    def until(self, p, kind):
        events = []
        while not events or events[-1]["kind"] != kind:
            events.append(self.read(p))
        return events

    def test_steer_not_taken_stays_queued_at_a_stop(self):
        # No tool boundary before the stop: the queue the driver settles with still holds the message, which the
        # server then keeps for the next turn. Nothing is lost, and nothing of the turn follows settled but done.
        with self.driver("antigravity") as (p, _):
            self.send(p, "send", turn=1, prompt="hold")
            self.until(p, "session")
            self.send(p, "steer", turn=1, id=1, text="Glenn: stop and look at this")
            self.assertEqual(self.read(p)["steer"], [1])
            self.send(p, "stop", turn=1)
            events = self.until(p, "done")
            self.assertEqual([e["kind"] for e in events][-2:], ["settled", "done"])
            self.assertEqual(events[-2]["aborted"], True)
            self.assertEqual(events[-1]["outcome"], "stopped")
            self.assertNotIn("queue", [e["kind"] for e in events])

    def test_native_steer_goes_into_the_running_turn(self):
        # Glenn, 2026-11-30: an empty Enter should "just wake up his primary session", never end its sub-agents. Every
        # rpc harness takes a message into the turn that runs, as recorded with a sub-agent running on: Codex and Muse
        # by turn/steer naming it (fixtures/codex-0.167.2-steer-wait.json, fixtures/muse-1.4.25-steer-wait.json), Grok
        # by _x.ai/interject (fixtures/grok-1.0.88-interject-wait.json), Antigravity as a prompt sent while one runs
        # (fixtures/antigravity-1.5.16-subagent-prompt-during.json). Each one the server writes goes to the harness, in
        # order and after the turn's own prompt, even one written before the turn started, and leaves the queue once
        # the harness took it in. Nothing is stopped.
        for h in ("codex", "muse", "grok", "antigravity"):
            with self.subTest(h=h), self.driver(h) as (p, account):
                self.assertIn("steer", p.driver_features)
                self.assertIn("settled", p.driver_features)
                (account / "steers").write_text("2")
                self.send(p, "send", turn=1, prompt="steer-wait")
                self.send(p, "steer", turn=1, id=1, text="q1\n\nq2")
                self.send(p, "steer", turn=1, id=2, text="q3")
                events = self.until(p, "done")
                kinds = [e["kind"] for e in events]
                queues = [e["steer"] for e in events if e["kind"] == "queue"]
                self.assertEqual(queues[0], [1])
                self.assertEqual(queues[-1], [])
                self.assertTrue(all(q in ([], [1], [2], [1, 2]) for q in queues), queues)
                self.assertEqual(kinds[-2:], ["settled", "done"])
                self.assertEqual(events[-2], {"kind": "settled", "turn": 1, "aborted": False})
                self.assertEqual(events[-1]["outcome"], "ok")
                steered = [json.loads(line) for line in (account / "steered.jsonl").read_text().splitlines()]
                self.assertEqual([s if isinstance(s, list) else [s] for s in steered], [["q1\n\nq2"], ["q3"]])
                methods = (account / "methods.log").read_text().split()
                self.assertNotIn("turn/interrupt", methods)
                self.assertNotIn("session/cancel", methods)

    def read_or_fail(self, p, why, guard=30):
        """The driver's next line; the test fails, rather than hangs, when none comes. The guard is never a step of
        the scenario: every line awaited follows from what the test wrote."""
        # A thread reads the lines: select on the pipe would miss lines already in the text stream's buffer.
        import queue
        if not hasattr(p, "lines"):
            p.lines = queue.Queue()

            def pump():
                try:
                    for line in iter(p.stdout.readline, ""):
                        p.lines.put(line)
                except (OSError, ValueError):
                    pass    # the pipe closed at the test's end
            threading.Thread(target=pump, daemon=True).start()
        try:
            return json.loads(p.lines.get(timeout=guard))
        except queue.Empty:
            self.fail(why)

    def test_antigravity_mail_not_held_behind_sub_agents(self):
        # Emma, 2026-12-02: twice in a day (59 and 22 minutes) messages from Glenn, Rowan and Stella sat in the driver
        # while her nexus-worker sub-agents ran. agy keeps a prompt open for as long as a sub-agent runs; the first
        # message written into the turn answers the turn's own prompt and runs at once
        # (fixtures/antigravity-1.5.16-subagent-prompt-during.json), but the driver then wrote nothing more into the
        # turn, so the next message waited for the sub-agents to end. Every one goes to agy as it comes, and each
        # leaves the queue once agy runs it, not at its answer, which comes only when the sub-agents end.
        recorded = json.loads((HERE / "fixtures" / "antigravity-1.5.16-subagent-prompt-during.json").read_text())
        spawn = [{"method": method, "params": params} for method, params in recorded["messages"]
                 if (params.get("update") or {}).get("name") == "invoke_subagent"]
        spawn = json.loads(json.dumps(spawn).replace(recorded["session"], "provider-session"))
        with self.driver("antigravity") as (p, account):
            (account / "acp-events.json").write_text(json.dumps(spawn))
            (account / "steers").write_text("2")
            self.send(p, "send", turn=1, prompt="steer-wait")
            self.send(p, "steer", turn=1, id=1, text="Nexus message from glenn: look at this")
            seen = []
            while [e["steer"] for e in seen if e["kind"] == "queue"] != [[1], []]:
                seen.append(self.read_or_fail(
                    p, f"the first message was not taken in while the sub-agent ran: {seen}"))
            # The count, with the sub-agent's Role, model and effort.
            self.assertIn({"kind": "child-agents", "count": 1, "labels": ["Hostname Runner"],
                           "models": ["gemini-4-neon"], "efforts": ["low"]}, seen)
            # The sub-agent runs, and agy runs the first message: the second goes to agy too, at once.
            self.send(p, "steer", turn=1, id=2, text="Nexus message from stella: and this")
            events = []
            while not events or events[-1]["kind"] != "done":
                events.append(self.read_or_fail(
                    p, f"the second message was held behind the running sub-agent: {seen + events}"))
            steered = [json.loads(line) for line in (account / "steered.jsonl").read_text().splitlines()]
            self.assertEqual(steered, [["Nexus message from glenn: look at this"],
                                       ["Nexus message from stella: and this"]])
            self.assertEqual([e["steer"] for e in events if e["kind"] == "queue"], [[2], []])
            self.assertEqual(events[-2:], [{"kind": "settled", "turn": 1, "aborted": False},
                                           {"kind": "done", "turn": 1, "outcome": "ok"}])
            methods = (account / "methods.log").read_text().split()
            self.assertNotIn("session/cancel", methods)

    def test_antigravity_back_to_back_steers_serialize_fifo_without_preempting_inflight_prompt(self):
        recorded = json.loads((HERE / "fixtures" / "antigravity-1.5.16-subagent-prompt-during.json").read_text())
        spawn = [{"method": method, "params": params} for method, params in recorded["messages"]
                 if (params.get("update") or {}).get("name") == "invoke_subagent"]
        spawn = json.loads(json.dumps(spawn).replace(recorded["session"], "provider-session"))
        s1 = "Please give Stella your hydrogen WIP"
        s2 = "So she can update the RESULTS.md"
        s3 = "And let me know once sent"
        with self.driver("antigravity") as (p, account):
            (account / "acp-events.json").write_text(json.dumps(spawn))
            (account / "steers").write_text("3")
            (account / "agy-inflight-ms").write_text("90")
            self.send(p, "send", turn=1, prompt="steer-wait")
            self.send(p, "steer", turn=1, id=1, text=s1, person=True)
            seen = []
            while [e["steer"] for e in seen if e["kind"] == "queue"] != [[1], []]:
                seen.append(self.read_or_fail(p, f"S1 was not taken in once P0 parked: {seen}"))
            self.send(p, "steer", turn=1, id=2, text=s2, person=True)
            self.send(p, "steer", turn=1, id=3, text=s3, person=True)
            events = []
            while not events or events[-1]["kind"] != "done":
                events.append(self.read_or_fail(p, f"turn did not finish cleanly: {seen + events}"))
            all_events = seen + events
            self.assertFalse((account / "preempted.jsonl").exists(),
                             f"an in-flight prompt was preempted mid-generation: {(account / 'preempted.jsonl').read_text() if (account / 'preempted.jsonl').exists() else ''}")
            steered = [json.loads(line) for line in (account / "steered.jsonl").read_text().splitlines()]
            self.assertEqual(steered, [[s1], [s2], [s3]])
            text_out = "".join(e["delta"] for e in all_events if e["kind"] == "text")
            self.assertEqual(text_out, f"ack:P0\nack:{s1}\nack:{s2}\nack:{s3}\n")
            queues = [e["steer"] for e in events if e["kind"] == "queue"]
            self.assertEqual(queues, [[2], [2, 3], [3], []], queues)
            self.assertEqual(events[-2:], [{"kind": "settled", "turn": 1, "aborted": False},
                                           {"kind": "done", "turn": 1, "outcome": "ok"}])

    def test_native_steer_refused_stays_queued(self):
        # The harness refuses a steer for a turn that ended first (fixtures/codex-0.167.2-steer-late.json: "no active
        # turn to steer"; fixtures/muse-1.4.25-steer-late.json: already_terminal): it stays in the queue the driver
        # settles with, and the server keeps it for the next turn. It is never written to the harness again.
        for h in ("codex", "muse"):
            with self.subTest(h=h), self.driver(h) as (p, account):
                self.send(p, "send", turn=1, prompt="steer-refuse")
                self.send(p, "steer", turn=1, id=1, text="look at this")
                events = self.until(p, "done")
                self.assertEqual([e["steer"] for e in events if e["kind"] == "queue"], [[1]])
                self.assertEqual(events[-2], {"kind": "settled", "turn": 1, "aborted": False})
                self.assertEqual(events[-1]["outcome"], "ok")
                self.assertEqual(len((account / "steered.jsonl").read_text().splitlines()), 1)

    def test_steer_refusals(self):
        # A steer for a turn never opened is the server's bug, refused; so is a follow-up, which no rpc driver names.
        for harness, lines in (("antigravity", [{"kind": "steer", "turn": 1, "id": 1, "text": "x"}]),
                               ("antigravity", [{"kind": "follow-up", "turn": 0, "id": 1, "text": "x"}])):
            with self.subTest(harness=harness, lines=lines), self.driver(harness) as (p, _):
                for line in lines:
                    p.stdin.write(json.dumps(line) + "\n")
                p.stdin.flush()
                self.assertEqual(self.read(p)["code"], "protocol")
                self.assertEqual(p.wait(timeout=5), 1)

    def test_pasted_images_reach_the_harness(self):
        # A 1 x 1 PNG as the window encodes a pasted one, uploaded by nexus-receive into the session's incoming folder.
        png = bytes.fromhex("89504e470d0a1a0a0000000d4948445200000001000000010802000000907753de0000000c4944415408d763"
                            "f8cfc000000301010018dd8db00000000049454e44ae426082")
        shown, big = "ab" * 12, "cd" * 12
        for h in HARNESSES:
            with self.subTest(h=h), self.driver(h) as (p, account):
                root = account.parents[4]
                for folder, name, data in ((shown, "pasted-image.png", png),
                                           (big, "huge.png", SCREENSHOT),
                                           ("ef" * 12, "notes.txt", b"a pasted text, left as its path")):
                    (root / "workspace" / "incoming" / folder).mkdir(parents=True)
                    (root / "workspace" / "incoming" / folder / name).write_bytes(data)
                (root / "workspace" / "incoming" / ("01" * 12)).symlink_to(root / "workspace" / "incoming" / shown)
                prompt = (f"Example? incoming/{shown}/pasted-image.png incoming/{big}/huge.png "
                          f"incoming/{'ef' * 12}/notes.txt incoming/{'01' * 12}/pasted-image.png")
                self.send(p, "send", turn=5, prompt=prompt)
                events = []
                while not events or events[-1]["kind"] != "done":
                    events.append(self.read(p))
                self.assertEqual(events[-1]["outcome"], "ok", events)
                seen = json.loads(next(root.rglob("images.json")).read_text())
                notices = [e["cause"] for e in events if e["kind"] == "error"]
                self.assertTrue(all("turn" not in e for e in events if e["kind"] == "error"))
                self.assertTrue(seen["text"].startswith(prompt))
                # Every harness takes a pasted image as an image: none is left as its path alone.
                self.assertFalse(any("takes no images" in n for n in notices), notices)
                # The 3292 x 1176 screenshot goes as an image too, scaled to 2000 x 714, where the machine has a tool
                # to scale it; where it has none, the AI and the person are told so.
                if image_fit.system_scaler() is None:
                    self.assertTrue(any(f"incoming/{big}/huge.png could not be given" in n for n in notices), notices)
                    given = [png]
                else:
                    self.assertEqual(notices, [])
                    self.assertIn(f"(nexus: incoming/{big}/huge.png is 3292 x 1176 pixels and 546862 bytes; "
                                  "it was attached scaled to 2000 x 714 (PNG, ", seen["text"])
                    self.assertEqual(len(seen["images"]), 2)
                    scaled = base64.b64decode(seen["images"][1].rsplit(";", 1)[-1].rsplit(",", 1)[-1])
                    self.assertEqual(backends.image_extent(scaled, "image/png"), (2000, 714))
                    self.assertLessEqual(len(scaled), backends.IMAGE_BYTES)
                    given = [png, scaled]
                b64s = [base64.b64encode(g).decode("ascii") for g in given]
                if h == "muse":
                    self.assertEqual(seen["images"], [f"image/png;{w}x{hh};{b}" for b, (w, hh)
                                                      in zip(b64s, [(1, 1), (2000, 714)])])
                elif h == "codex":
                    self.assertEqual(seen["images"], [f"data:image/png;base64,{b}" for b in b64s])
                else:
                    self.assertEqual(seen["images"], [f"image/png;{b}" for b in b64s])

    def test_pasted_images_reach_antigravity_on_steered_prompt(self):
        png = bytes.fromhex("89504e470d0a1a0a0000000d4948445200000001000000010802000000907753de0000000c4944415408d763"
                            "f8cfc000000301010018dd8db00000000049454e44ae426082")
        shown = "930452db8840e48a2441a45b"
        with self.driver("antigravity") as (p, account):
            root = account.parents[4]
            (root / "workspace" / "incoming" / shown).mkdir(parents=True)
            (root / "workspace" / "incoming" / shown / "pasted-image.png").write_bytes(png)
            (account / "steers").write_text("1")
            self.send(p, "send", turn=1, prompt="steer-wait")
            self.send(p, "steer", turn=1, id=1, text=f"incoming/{shown}/pasted-image.png\n\nis this a bug then?")
            events = self.until(p, "done")
            self.assertEqual(events[-1]["outcome"], "ok", events)
            b64 = base64.b64encode(png).decode("ascii")
            steered_imgs = [json.loads(line) for line in (account / "steered-images.jsonl").read_text().splitlines()]
            self.assertEqual(steered_imgs, [[f"image/png;{b64}"]])


SCREENSHOT = (Path(__file__).resolve().parent.parent / "claude" / "test" / "fixtures"
              / "pasted-screenshot-3292x1176.png").read_bytes()


def png_of(w, h):
    """A 1 x 1 PNG's bytes with the header saying `w` x `h`."""
    b = bytearray(PastedImages.PNG)
    b[16:20], b[20:24] = w.to_bytes(4, "big"), h.to_bytes(4, "big")
    return bytes(b)


def fake_scaler(size=100, calls=None):
    """A scaler that writes a header-only image of the size asked for, `size` bytes long (or size(side, to))."""
    def scale(data, kind, side, to):
        if calls is not None:
            calls.append(f"{kind}>{to}@{side}")
        w, h = image_fit.fitted(backends.image_extent(data, kind) or (1, 1), side)
        n = size(side, to) if callable(size) else size
        if to == "image/png":
            head = png_of(w, h)
        else:
            head = bytes([0xFF, 0xD8, 0xFF, 0xC0, 0, 17, 8]) + h.to_bytes(2, "big") + w.to_bytes(2, "big") + b"\x03"
        return head + bytes(max(0, n - len(head)))
    return scale


def assert_within_limits(case, images):
    total = 0
    for _, kind, data in images:
        case.assertEqual(backends.image_type(data), kind)
        size = backends.image_extent(data, kind)
        case.assertTrue(size and min(size) > 0 and max(size) <= image_fit.FIT_SIDE, size)
        case.assertLessEqual(len(data), backends.IMAGE_BYTES)
        total += len(data)
    case.assertLessEqual(total, image_fit.PROMPT_IMAGE_BYTES)
    case.assertLessEqual(len(images), backends.IMAGE_COUNT)


class PastedImages(unittest.TestCase):
    """backends.pasted_images over a workspace the AI changes while it is read."""

    PNG = bytes.fromhex("89504e470d0a1a0a0000000d4948445200000001000000010802000000907753de0000000c4944415408d763"
                        "f8cfc000000301010018dd8db00000000049454e44ae426082")

    def test_a_file_swapped_for_a_link_after_its_check_is_not_read(self):
        # The file the prompt names is a plain file when it is looked at, and a link to an image outside the
        # workspace by the time it is read: what is read is never what the link points at.
        with tempfile.TemporaryDirectory() as root:
            root = Path(root).resolve()
            outside = root / "outside.png"
            outside.write_bytes(self.PNG)
            folder = root / "workspace" / "incoming" / ("ab" * 12)
            folder.mkdir(parents=True)
            (folder / "pasted-image.png").symlink_to(outside)
            looked = os.lstat(outside)
            with patch.object(Path, "lstat", lambda self: looked):
                images, refused, scaled = backends.pasted_images(f"see incoming/{'ab' * 12}/pasted-image.png",
                                                                 root / "workspace")
            self.assertEqual((images, refused, scaled), ([], [], []))

    def test_a_folder_that_is_a_link_is_not_read(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root).resolve()
            real = root / "elsewhere"
            real.mkdir()
            (real / "pasted-image.png").write_bytes(self.PNG)
            (root / "workspace" / "incoming").mkdir(parents=True)
            (root / "workspace" / "incoming" / ("ab" * 12)).symlink_to(real)
            self.assertEqual(backends.pasted_images(f"see incoming/{'ab' * 12}/pasted-image.png", root / "workspace"),
                             ([], [], []))
            (root / "workspace" / "incoming" / ("ab" * 12)).unlink()
            (root / "workspace" / "incoming").rmdir()
            (root / "other" / ("ab" * 12)).mkdir(parents=True)
            (root / "other" / ("ab" * 12) / "pasted-image.png").write_bytes(self.PNG)
            (root / "workspace" / "incoming").symlink_to(root / "other")
            self.assertEqual(backends.pasted_images(f"see incoming/{'ab' * 12}/pasted-image.png", root / "workspace"),
                             ([], [], []))

    def test_a_file_past_what_a_paste_may_be_is_read_only_to_the_cap(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root).resolve()
            folder = root / "incoming" / ("ab" * 12)
            folder.mkdir(parents=True)
            (folder / "huge.png").write_bytes(self.PNG + bytes(image_fit.PASTE_BYTES))
            images, refused, _ = backends.pasted_images(f"see incoming/{'ab' * 12}/huge.png", root, fake_scaler())
            self.assertEqual(images, [])
            self.assertEqual(refused, [f"incoming/{'ab' * 12}/huge.png is {len(self.PNG) + image_fit.PASTE_BYTES} "
                                       "bytes, past the 33554432 a pasted file may be"])

    def workspace(self, root, files):
        for i, (name, data) in enumerate(files):
            folder = root / "incoming" / f"{i + 1:024x}"
            folder.mkdir(parents=True)
            (folder / name).write_bytes(data)
        return " ".join(f"incoming/{i + 1:024x}/{name}" for i, (name, _) in enumerate(files))

    def test_a_large_image_is_scaled_to_fit_and_given_only_an_unreadable_one_is_not(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root).resolve()
            prompt = self.workspace(root, [("big.png", self.PNG + bytes(backends.IMAGE_BYTES)),
                                           ("wide.png", png_of(9000, 10)), ("broken.png", self.PNG[:12]),
                                           ("small.png", self.PNG)])
            images, refused, scaled = backends.pasted_images(prompt, root, fake_scaler())
            self.assertEqual([r.split("/")[-1] for r, _, _ in images], ["big.png", "wide.png", "small.png"])
            self.assertEqual([backends.image_extent(d, k) for _, k, d in images], [(1, 1), (2000, 2), (1, 1)])
            self.assertEqual(len(refused), 1)
            self.assertIn("broken.png is a damaged PNG", refused[0])
            self.assertEqual(len(scaled), 2)
            self.assertRegex(scaled[1], r"wide\.png is 9000 x 10 pixels and \d+ bytes; it was attached scaled to "
                                        r"2000 x 2 \(PNG, 100 bytes\), and the file is the original")
            assert_within_limits(self, images)

    def test_fitting_goes_png_then_jpeg_then_smaller(self):
        calls = []
        scale = fake_scaler(lambda side, to: side * side + 1 if to == "image/png" else side * side // 2, calls)
        out, kind, size, was = image_fit.fit_image(png_of(4096, 4096) + bytes(13_000_000), "image/png", (4096, 4096),
                                                   backends.IMAGE_BYTES, scale, backends.image_type,
                                                   backends.image_extent)
        self.assertTrue(was)
        self.assertEqual(kind, "image/jpeg")
        self.assertLessEqual(len(out), backends.IMAGE_BYTES)
        self.assertEqual(calls[:2], ["image/png>image/png@2000", "image/png>image/jpeg@2000"])
        # With no tool on the machine, a large image cannot be scaled, and says so; one that fits goes as it is.
        self.assertEqual(image_fit.fit_image(png_of(4096, 10), "image/png", (4096, 10), backends.IMAGE_BYTES, None,
                                             backends.image_type, backends.image_extent),
                         "this machine has no image tool to scale it (sips, Pillow or ImageMagick)")
        self.assertEqual(image_fit.fit_image(self.PNG, "image/png", (1, 1), backends.IMAGE_BYTES, None,
                                             backends.image_type, backends.image_extent), (self.PNG, "image/png", (1, 1), False))

    def test_many_large_images_in_a_prompt_all_fit_and_twenty_go(self):
        with tempfile.TemporaryDirectory() as root:
            root = Path(root).resolve()
            prompt = self.workspace(root, [("p.png", png_of(3292, 1176) + bytes(4_000_000))] * 25)
            images, refused, scaled = backends.pasted_images(prompt, root, fake_scaler(lambda side, to: side * side // 4))
            self.assertEqual(len(images), 20)
            self.assertEqual(len(scaled), 20)
            self.assertEqual(len(refused), 5)
            self.assertIn("past the 20 images", refused[0])
            assert_within_limits(self, images)

    def test_the_machine_tool_runs_on_a_copy(self):
        runs = []

        def run(argv):
            runs.append((argv, Path(next(a for a in argv if "/in." in a).removesuffix("[0]")).read_bytes()))
            return False
        self.assertIsNone(image_fit.system_scaler("/usr/bin/sips", run)(self.PNG, "image/png", 2000, "image/jpeg"))
        self.assertIsNone(image_fit.system_scaler("/usr/bin/magick", run)(self.PNG, "image/webp", 1500, "image/png"))
        self.assertEqual(runs[0][0][:8], ["/usr/bin/sips", "-s", "format", "jpeg", "-s", "formatOptions", "85", "-Z"])
        self.assertEqual(runs[0][1], self.PNG)
        self.assertRegex(" ".join(runs[1][0]), r"in\.webp\[0\] -auto-orient -resize 1500x1500> .*out\.png$")
        self.assertIsNone(image_fit.system_scaler(""))

    def test_the_real_screenshot_is_scaled_by_the_machine_tool(self):
        # sips, on the Mac runner (.github/python-mac-tests.txt): a Linux runner need not have an image tool.
        with tempfile.TemporaryDirectory() as root:
            root = Path(root).resolve()
            prompt = self.workspace(root, [("pasted-image.png", SCREENSHOT)])
            images, refused, scaled = backends.pasted_images(prompt, root)
            self.assertEqual(refused, [])
            self.assertEqual([backends.image_extent(d, k) for _, k, d in images], [(2000, 714)])
            assert_within_limits(self, images)


class ChildLabels(unittest.TestCase):
    """Turn.child_agents carries each child's label beside the count (docs/driver-protocol.md, child-agents)."""

    def emitted(self, steps):
        turn = driver.Turn.__new__(driver.Turn)
        turn.children, turn.agent_count, turn.programs = 0, 0, set()
        turn.agents = backends.GrokAgents("root")
        out = []
        with patch.object(driver, "emit", lambda kind, **f: out.append({"kind": kind, **f})):
            for step in steps:
                step(turn)
        return out

    def spawn(self, child, description=None):
        update = {"sessionUpdate": "subagent_spawned", "subagent_id": child}
        if description is not None:
            update["description"] = description
        return lambda turn: turn.child_agents(turn.agents.update(
            "_x.ai/session_notification", {"sessionId": "root", "update": update}))

    def test_labels_follow_the_children(self):
        out = self.emitted([self.spawn("a", "hostname  probe\nnow"), self.spawn("b"),
                            lambda turn: turn.program("p", True), lambda turn: turn.reaped()])
        self.assertEqual(out, [{"kind": "child-agents", "count": 1, "labels": ["hostname probe now"]},
                               {"kind": "child-agents", "count": 2, "labels": ["hostname probe now", ""]},
                               {"kind": "child-agents", "count": 3, "labels": ["hostname probe now", "", ""]},
                               {"kind": "child-agents", "count": 0}])

    def test_no_label_said_sends_the_count_alone(self):
        self.assertEqual(self.emitted([self.spawn("a")]), [{"kind": "child-agents", "count": 1}])

    def test_a_label_is_cut_to_one_line_of_120(self):
        out = self.emitted([self.spawn("a", "x" * 300)])
        self.assertEqual(len(out[0]["labels"][0]), 120)

    def test_a_label_has_no_control_character(self):
        # Every C0 and C1 control, DEL, and the separators: a label the server would refuse once ended the driver.
        out = self.emitted([self.spawn("a", "a\x00b\x07c\x7fd\x85e\x9ff\u2028g")])
        self.assertEqual(out[0]["labels"], ["a b c d e f g"])

    def test_at_most_1024_labels_go_and_the_count_stays(self):
        out = self.emitted([self.spawn("c%04d" % i, "w%d" % i) for i in range(1050)])
        self.assertEqual(out[-1]["count"], 1050)
        self.assertEqual(len(out[-1]["labels"]), 1024)
        self.assertEqual(out[-1]["labels"][0], "w0")
        self.assertEqual(out[-1]["labels"][1023], "w1023")


class WakeSummaries(unittest.TestCase):
    """A finished sub-agent's result as a wake gives it (rough edge 5): within the same 400 characters, cut at the last
    sentence's end, else the last word, never mid-sentence. Plant: cut at the limit, and the line ends mid-word."""

    def test_shared_summary_and_recognition(self):
        corpus = HERE.parents[1] / "tests" / "driver" / "wake_cases.json"
        cases = [c for c in json.loads(corpus.read_text(encoding="utf-8"))["cases"] if not c.get("commands")]
        self.assertTrue(cases)
        for case in cases:
            prompt = backends.woke(case["results"])
            self.assertEqual(prompt, case["prompt"])
            self.assertTrue(backends.is_wake_or_peer_turn(SimpleNamespace(prompt=prompt)))
            self.assertFalse(backends.is_wake_or_peer_turn(SimpleNamespace(prompt=prompt, had_person_steer=True)))

    def test_count_includes_hidden_results(self):
        lines = backends.woke(["Done. " + "x" * 400] + list(map(str, range(16)))).splitlines()
        self.assertEqual(len(lines), 17)
        self.assertEqual(lines[:2], ["17 sub-agents finished:", "- Done. …"])
        self.assertEqual(lines[-1], "- 14")

    def test_a_long_result_ends_at_a_sentence(self):
        result = "worker: " + "The build passed on every bench. " * 11 + "Then the docs were checked and updated too"
        line = backends.woke([result]).split("\n- ", 1)[1]
        self.assertTrue(line.endswith("bench. …"), line)
        self.assertLessEqual(len(line), 400)
        self.assertTrue(result.startswith(line[:-len(" …")]))

    def test_with_no_sentence_end_it_ends_at_a_word(self):
        result = "worker: " + "word " * 100
        line = backends.woke([result]).split("\n- ", 1)[1]
        self.assertTrue(line.endswith("word …"), line)
        self.assertLessEqual(len(line), 400)

    def test_a_short_result_is_whole_and_one_with_no_space_is_cut_at_the_limit(self):
        self.assertEqual(backends.woke(["worker: done. More"]), "1 sub-agent finished:\n- worker: done. More")
        self.assertEqual(backends.sentence_cut("x" * 500, 400), "x" * 400)
        self.assertEqual(backends.sentence_cut("Done. " + "y" * 500, 400), "Done.")
        self.assertEqual(backends.sentence_cut("Is it? Yes! " + "z" * 500, 400), "Is it? Yes!")
        self.assertEqual(backends.sentence_cut("v1.2 is out " + "q" * 500, 400), "v1.2 is out")


class ChildModels(unittest.TestCase):
    """/agents: Turn.child_agents carries each child's model and effort beside its label, as each harness reports or
    resolves them at the child's start (docs/driver-protocol.md, child-agents models and efforts)."""

    def emitted(self, agents, steps):
        turn = driver.Turn.__new__(driver.Turn)
        turn.children, turn.agent_count, turn.programs = 0, 0, set()
        turn.agents = agents
        out = []
        with patch.object(driver, "emit", lambda kind, **f: out.append({"kind": kind, **f})):
            for step in steps:
                step(turn)
        return out

    def test_codex_gives_model_and_effort(self):
        def started(agent, model, effort):
            return lambda turn: turn.child_agents(turn.agents.update("item/completed", {"threadId": "root", "item": {
                "type": "subAgentActivity", "kind": "started", "agentThreadId": agent, "agentPath": "/root/" + agent,
                "model": model, "reasoningEffort": effort}}))
        out = self.emitted(backends.CodexAgents("root"), [started("a", "gpt-5.5", "high"), started("b", None, None),
                                                         lambda turn: turn.program("p", True)])
        self.assertEqual(out[-1], {"kind": "child-agents", "count": 3, "labels": ["/root/a", "/root/b", ""],
                                   "models": ["gpt-5.5", "", ""], "efforts": ["high", "", ""]})

    def test_codex_recorded_spawn_names_its_model(self):
        recorded = json.loads((HERE / "fixtures" / "codex-0.167.2-subagent-early-turn.json").read_text())
        agents = backends.CodexAgents(recorded["session"])
        seen = []
        for method, params, *_ in recorded["messages"]:
            agents.update(method, params)
            if agents.runs() and agents.runs() not in seen:
                seen.append(agents.runs())
        self.assertEqual(seen, [[("fake", "")]])

    def test_grok_gives_the_model_and_its_worker_types_effort(self):
        def spawn(child, model):
            update = {"sessionUpdate": "subagent_spawned", "subagent_id": child, "description": "w " + child}
            if model is not None:
                update["model"] = model
            return lambda turn: turn.child_agents(turn.agents.update(
                "_x.ai/session_notification", {"sessionId": "root", "update": update}))
        out = self.emitted(backends.GrokAgents("root"), [spawn("a", "grok-4"), spawn("b", None)])
        self.assertEqual(out[-1], {"kind": "child-agents", "count": 2, "labels": ["w a", "w b"],
                                   "models": ["grok-4", ""]})
        recorded = json.loads((HERE / "fixtures" / "grok-1.0.88-task-wait.json").read_text())
        agents = backends.GrokAgents(recorded["session"])
        seen = []
        for message in recorded["notifications"]:
            for method, params in ([message] if isinstance(message[0], str) else message):
                agents.update(method, params)
                if agents.runs() and agents.runs() not in seen:
                    seen.append(agents.runs())
        # Grok reports no effort: a nexus-worker's is its type's, medium (grok_account.worker_effort).
        self.assertEqual(seen, [[("grok-fake", "medium")]])

    def test_muse_and_antigravity_send_none_when_no_model_or_role_is_known(self):
        muse = backends.MuseAgents()
        out = self.emitted(muse, [lambda turn: turn.child_agents(turn.agents.update("item/started", {"item": {
            "kind": "subagent", "itemId": "i1", "agentPath": "main/x/1", "status": "inProgress"}}))])
        self.assertEqual(out, [{"kind": "child-agents", "count": 1, "labels": ["main/x/1"]}])
        agy = backends.AntigravityAgents("root")
        def call(status):
            return lambda turn: turn.child_agents(turn.agents.update("session/update", {"sessionId": "root", "update": {
                "sessionUpdate": "tool_call" if status == "pending" else "tool_call_update", "toolCallId": "c1",
                "name": "invoke_subagent", "rawInput": {"Role": "Runner"}, "status": status}}))
        out = self.emitted(agy, [call("pending"), call("completed")])
        self.assertEqual(out, [{"kind": "child-agents", "count": 1, "labels": ["Runner"]}])

    def test_muse_counts_no_child_it_answers_target_missing_for(self):
        # An AI's 27 children read accepted for 11 hours (2026-12-08) while subagent_status, _wait and _cancel said
        # target_missing: a child Muse no longer knows runs nothing, so the count and the labels drop it.
        muse = backends.MuseAgents()

        def child(n):
            return lambda turn: turn.child_agents(turn.agents.update("item/started", {"item": {
                "kind": "subagent", "itemId": f"i{n}", "subagentId": f"subagent-{n}", "agentPath": f"main/x/{n}",
                "status": "inProgress", "controlStatus": "accepted"}}))

        def cancel(n, said):
            return lambda turn: turn.child_agents(turn.agents.update("item/completed", {"item": {
                "kind": "toolCall", "itemId": f"c{n}", "tool": "subagent_cancel", "status": "failed",
                "args": json.dumps({"command_id": "c", "subagent_id": f"subagent-{n}"}), "visibleOutput": said}}))

        out = self.emitted(muse, [child(1), child(2), cancel(1, json.dumps({"status": "rejected",
                                                                              "reason": "target_missing"})),
                                  cancel(2, json.dumps({"status": "cancelled"}))])
        self.assertEqual(out[-1], {"kind": "child-agents", "count": 1, "labels": ["main/x/2"]})

    def test_muse_reports_item_role_and_parent_models_and_efforts(self):
        muse = backends.MuseAgents(model="muse-wonder-1.0", effort="high")

        def ev(method, **item):
            return lambda turn: turn.child_agents(turn.agents.update(method, {"item": item}))

        out = self.emitted(muse, [
            # Known role ("general-purpose") from item.role -> muse-spark-1.3 / medium.
            ev("item/started", kind="subagent", itemId="s1", agentPath="main/general-purpose/1",
               role="general-purpose", status="inProgress", controlStatus="running"),
            # Known role ("spark") inferred from agentPath when role is omitted.
            ev("item/started", kind="subagent", itemId="s2", agentPath="main/spark/2",
               status="inProgress", controlStatus="accepted"),
            # Explicit modelId + reasoningEffort reported on the item overrides role defaults.
            ev("item/started", kind="subagent", itemId="s3", agentPath="main/general-purpose/3",
               role="general-purpose", modelId="muse-ember-1.0", reasoningEffort="low",
               status="inProgress", controlStatus="running"),
            # Custom/unknown role inherits parent session's model and effort.
            ev("item/started", kind="reminderChild", itemId="r1", agentPath="main/custom/4",
               status="inProgress"),
            # Ending s2 removes its model and effort in lockstep with labels.
            ev("item/updated", kind="subagent", itemId="s2", agentPath="main/spark/2",
               status="inProgress", controlStatus="resultReady"),
        ])
        self.assertEqual(out[-1], {
            "kind": "child-agents",
            "count": 3,
            "labels": ["main/general-purpose/1", "main/general-purpose/3", "main/custom/4"],
            "models": ["muse-spark-1.3", "muse-ember-1.0", "muse-wonder-1.0"],
            "efforts": ["medium", "low", "high"],
        })

    def test_antigravity_guesses_pro_as_helium_and_flash_as_hydrogen(self):
        # Emma's children, 2026-12-18 (agy 1.6.0, the children's transcript.jsonl): Model pro ran
        # gemini-helium-tiered-xhigh, Model flash gemini-4-hydrogen-tiered-high.
        offered = ["gemini-4-neon", "gemini-4-carbon", "gemini-helium", "gemini-4-hydrogen"]
        levels = ["low", "medium", "high", "xhigh"]
        agy = backends.AntigravityAgents(
            "root", model="gemini-4-neon", effort="medium", offered=offered,
            efforts={"gemini-4-neon": levels, "gemini-4-carbon": levels[:3], "gemini-helium": levels,
                     "gemini-4-hydrogen": levels},
            default_efforts={"gemini-helium": "high", "gemini-4-hydrogen": "high"}, brain_dir=None)
        self.assertEqual(agy._resolve_spawn("pro", "nexus-worker"), ("gemini-helium", "xhigh"))
        self.assertEqual(agy._resolve_spawn("flash", "nexus-worker"), ("gemini-4-hydrogen", "high"))
        self.assertEqual(agy._resolve_spawn(None, "nexus-worker"), ("gemini-4-neon", "medium"))
        self.assertEqual(backends._split_antigravity_model_id("gemini-helium-tiered-xhigh", offered),
                         ("gemini-helium", "xhigh"))

    def test_antigravity_resolves_tiers_transcripts_and_preserves_across_resume_and_list(self):
        with tempfile.TemporaryDirectory() as tmp:
            brain = Path(tmp) / "brain"
            offered = ["gemini-4-neon", "gemini-4-carbon", "gemini-4-hydrogen", "gemini-pro-orchestrator"]
            efforts = {
                "gemini-4-neon": ["low", "medium", "high", "xhigh"],
                "gemini-4-carbon": ["low", "medium", "high"],
                "gemini-4-hydrogen": ["low", "medium", "high", "xhigh"],
                "gemini-pro-orchestrator": [],
            }
            defaults = {"gemini-4-neon": "high", "gemini-4-carbon": "high", "gemini-4-hydrogen": "high"}
            agy = backends.AntigravityAgents(
                "root", model="gemini-4-carbon", effort="high",
                offered=offered, efforts=efforts, default_efforts=defaults, brain_dir=brain,
            )

            def invoke(call_id, cid, role, *, model=None, type_name="nexus-worker"):
                raw = {"Role": role, "TypeName": type_name}
                if model is not None:
                    raw["Model"] = model
                out_txt = json.dumps({"conversationId": cid})
                return [
                    lambda turn: turn.child_agents(turn.agents.update("session/update", {"sessionId": "root", "update": {
                        "sessionUpdate": "tool_call", "toolCallId": call_id, "name": "invoke_subagent",
                        "rawInput": raw, "status": "in_progress"}})),
                    lambda turn: turn.child_agents(turn.agents.update("session/update", {"sessionId": "root", "update": {
                        "sessionUpdate": "tool_call_update", "toolCallId": call_id, "status": "completed",
                        "rawOutput": out_txt}})),
                ]

            steps = (
                invoke("c1", "cid-inherit", "Coordinator")
                + invoke("c2", "cid-flash", "Solver", model="flash")
                + invoke("c3", "cid-lite", "Fast", model="flash_lite")
                + invoke("c4", "cid-pro", "Reviewer", model="pro")
                + invoke("c5", "cid-browser", "Web", type_name="browser")
                + invoke("c6", "cid-orch", "Planner", model="gemini-pro-orchestrator")
            )
            out = self.emitted(agy, steps)
            self.assertEqual(out[-1], {
                "kind": "child-agents",
                "count": 6,
                "labels": ["Coordinator", "Solver", "Fast", "Reviewer", "Web", "Planner"],
                "models": [
                    "gemini-4-carbon", "gemini-4-hydrogen", "gemini-4-hydrogen",
                    "gemini-4-hydrogen", "gemini-4-hydrogen", "gemini-pro-orchestrator",
                ],
                "efforts": ["high", "high", "low", "xhigh", "high", ""],
            })

            # Write a live transcript for cid-lite showing tiered medium effort; next update refines it.
            log_dir = brain / "cid-lite" / ".system_generated" / "logs"
            log_dir.mkdir(parents=True)
            (log_dir / "transcript.jsonl").write_text(
                json.dumps({"stepIndex": 1, "type": "model", "model": "gemini-4-hydrogen-tiered-medium"}) + "\n"
            )
            out = self.emitted(agy, [
                lambda turn: turn.child_agents(turn.agents.update("session/update", {"sessionId": "root", "update": {
                    "sessionUpdate": "usage_update", "used": 100, "size": 1000}})),
            ])
            self.assertEqual(agy.runs()[2], ("gemini-4-hydrogen", "medium"))

            # manage_subagents(list) marks cid-flash idle and adopts pre-existing cid-adopted while keeping cid-flash's
            # bound (gemini-4-hydrogen, high) when resumed later via send_message, even if parent switches model/effort.
            agy.set_parent("gemini-4-neon", "low")
            list_rows = [
                {"conversationId": "cid-inherit", "role": "Coordinator", "state": "running"},
                {"conversationId": "cid-flash", "role": "Solver", "state": "idle"},
                {"conversationId": "cid-adopted", "role": "Adopted", "state": "running"},
            ]
            out = self.emitted(agy, [
                lambda turn: turn.child_agents(turn.agents.update("session/update", {"sessionId": "root", "update": {
                    "sessionUpdate": "tool_call", "toolCallId": "m1", "name": "manage_subagents",
                    "rawInput": {"Action": "list"}, "status": "in_progress"}})),
                lambda turn: turn.child_agents(turn.agents.update("session/update", {"sessionId": "root", "update": {
                    "sessionUpdate": "tool_call_update", "toolCallId": "m1", "status": "completed",
                    "rawOutput": json.dumps(list_rows)}})),
                lambda turn: turn.child_agents(turn.agents.update("session/update", {"sessionId": "root", "update": {
                    "sessionUpdate": "tool_call", "toolCallId": "s1", "name": "send_message",
                    "rawInput": {"Recipient": "cid-flash", "Message": "resume"}, "status": "in_progress"}})),
                lambda turn: turn.child_agents(turn.agents.update("session/update", {"sessionId": "root", "update": {
                    "sessionUpdate": "tool_call_update", "toolCallId": "s1", "status": "completed"}})),
            ])
            self.assertEqual(out[-1], {
                "kind": "child-agents",
                "count": 3,
                "labels": ["Coordinator", "Adopted", "Solver"],
                "models": ["gemini-4-carbon", "gemini-4-neon", "gemini-4-hydrogen"],
                "efforts": ["high", "low", "high"],
            })

            # Parking the host between turns clears running count while keeping parent catalog, brain_dir and idle
            # workers' Role, model and effort for send_message on the next turn.
            agy.park()
            self.assertEqual(len(agy.running), 0)
            out = self.emitted(agy, [
                lambda turn: turn.child_agents(turn.agents.update("session/update", {"sessionId": "root", "update": {
                    "sessionUpdate": "tool_call", "toolCallId": "s2", "name": "send_message",
                    "rawInput": {"Recipient": "cid-flash", "Message": "next turn"}, "status": "in_progress"}})),
                lambda turn: turn.child_agents(turn.agents.update("session/update", {"sessionId": "root", "update": {
                    "sessionUpdate": "tool_call_update", "toolCallId": "s2", "status": "completed"}})),
            ] + invoke("c7", "cid-inherit-2", "SecondTurn"))
            self.assertEqual(out[-1], {
                "kind": "child-agents",
                "count": 2,
                "labels": ["Solver", "SecondTurn"],
                "models": ["gemini-4-hydrogen", "gemini-4-neon"],
                "efforts": ["high", "low"],
            })

    def test_muse_prompt_keeps_default_session_model_when_turn_model_unset(self):
        import argparse

        class FakeRpc:
            def __init__(self):
                self.interrupt = None
                self.calls = []

            async def call(self, method, params=None, *args, **kwargs):
                self.calls.append((method, params))
                if method == "turn/start":
                    return {"turnId": "t1"}
                return {}

            async def event(self):
                return ("turn/completed", {"sessionId": "m-sid", "turnId": "t1", "terminal": "completed"})

        args = argparse.Namespace(harness="muse", account="", cwd="/tmp", model=None, effort=None,
                                  resume=None, instructions="", host_ended=None)
        turn = driver.Turn(args, "hello", 1)
        turn.sid = "m-sid"
        turn.slots = backends.SpawnSlots(64)
        turn.agents = backends.MuseAgents(model="muse-wonder-1.0", effort="high")
        asyncio.run(backends.muse_prompt(FakeRpc(), turn))
        self.assertEqual((turn.agents.parent_model, turn.agents.parent_effort), ("muse-wonder-1.0", "high"))

    def test_child_models_and_efforts_up_to_1024(self):
        muse = backends.MuseAgents(model="muse-wonder-1.0", effort="high")
        steps = [
            (lambda i: lambda turn: turn.child_agents(turn.agents.update("item/started", {"item": {
                "kind": "subagent", "itemId": f"s{i}", "agentPath": f"main/general-purpose/{i}",
                "role": "general-purpose", "status": "inProgress", "controlStatus": "running"}})))(i)
            for i in range(1050)
        ]
        out = self.emitted(muse, steps)
        self.assertEqual(out[-1]["count"], 1050)
        self.assertEqual(len(out[-1]["labels"]), 1024)
        self.assertEqual(out[-1]["models"], ["muse-spark-1.3"] * 1024)
        self.assertEqual(out[-1]["efforts"], ["medium"] * 1024)


class NotesTools(unittest.TestCase):
    """The notes on the rpc driver's tools (docs/notes.md): nexus_bus_send's at, in, key and every, and nexus_bus_status's
    scheduled, cancel and board verbs, checked here and handed to the server with their arguments."""

    def test_a_send_takes_at_or_in_not_both(self):
        from nexus_rpc.bus_tool import native_message
        base = {"to": "ada", "subject": "Check the profile", "body": "It ends at 16:40."}
        for timed in ({"at": "2026-12-02T16:45Z"}, {"at": "2026-12-02T16:45:30Z"}, {"in": "40m"}, {"in": "1h30m"}, {}):
            self.assertTrue(native_message({**base, **timed}), timed)
        for bad in ({"at": "2026-12-02T16:45Z", "in": "40m"}, {"at": "2026-12-02T16:45"}, {"at": "tomorrow"},
                    {"in": "40"}, {"in": "2w"}, {"in": 40}, {"key": "ci-watch"}, {"in": "40m", "key": "CI"},
                    {"in": "40m", "key": "-x"}, {"in": "40m", "key": 3}):
            self.assertFalse(native_message({**base, **bad}), bad)
        self.assertTrue(native_message({**base, "in": "40m", "key": "ci-watch"}))

    def test_a_timer_takes_every_with_a_key(self):
        # docs/notes.md, "Timers": every, a duration in the grammar of in, with a key; the server checks 5m to 30d.
        from nexus_rpc.bus_tool import native_message
        base = {"to": "ada", "subject": "Standup", "body": "Read the night's CI."}
        for good in ({"every": "1d", "key": "standup"}, {"every": "30m", "key": "q", "in": "10m"},
                     {"every": "1d", "key": "standup", "at": "2026-12-05T08:00Z"}, {"every": "1h30m", "key": "k"}):
            self.assertTrue(native_message({**base, **good}), good)
        for bad in ({"every": "1d"}, {"every": "daily", "key": "k"}, {"every": "2w", "key": "k"}, {"every": 86400, "key": "k"},
                    {"every": "1d", "key": "K"}, {"every": "1d", "key": "k", "at": "2026-12-05T08:00Z", "in": "1h"}):
            self.assertFalse(native_message({**base, **bad}), bad)

    def test_a_timer_goes_only_to_a_server_that_repeats(self):
        base = {"to": "ada", "subject": "Standup", "body": "b", "at": "2026-12-05T08:00Z", "every": "1d", "key": "standup"}
        asked = []

        async def mail_request(kind, args, result):
            asked.append((kind, args))
            return result("Scheduled timer nw-1")

        def turn(repeats):
            t = driver.Turn.__new__(driver.Turn)
            t.mail_request = mail_request
            if repeats is not None:
                t.repeat_wakes = repeats
            return t
        # A server that does not name repeat-wakes (or a driver told nothing): refused here, with what to do.
        for old in (None, False):
            answer = asyncio.run(turn(old).send_mail(base))
            self.assertTrue(answer["isError"])
            self.assertIn("does not repeat timed messages (every): update nexus", answer["content"][0]["text"])
        # No key: refused in words, before anything else.
        keyless = {k: v for k, v in base.items() if k != "key"}
        answer = asyncio.run(turn(True).send_mail(keyless))
        self.assertTrue(answer["isError"])
        self.assertIn("needs a key", answer["content"][0]["text"])
        self.assertEqual(asked, [])
        answer = asyncio.run(turn(True).send_mail(base))
        self.assertFalse(answer["isError"])
        self.assertEqual(asked, [("bus-send", base)])
        # A wake that does not repeat still goes to a server from before timers.
        asked.clear()
        once = {k: v for k, v in base.items() if k != "every"}
        self.assertFalse(asyncio.run(turn(False).send_mail(once))["isError"])
        self.assertEqual(asked, [("bus-send", once)])

    def test_the_notes_verbs_carry_their_arguments(self):
        from nexus_rpc.bus_tool import status_query
        post = {"action": "board post", "text": "Who takes the build?", "to": "nexus/emma", "attach": ["out/log.txt"]}
        for good in ({"action": "scheduled"}, {"action": "cancel", "id": "nw-4"}, {"action": "board"},
                     {"action": "board all"}, post,
                     {"action": "board post", "text": "shared"}, {"action": "board read", "id": "nb-7"},
                     {"action": "board take", "id": "nb-7"}, {"action": "board save", "id": "nb-7", "name": "log.txt"}):
            self.assertEqual(status_query(good), good)
        self.assertEqual(status_query({"action": "cancel", "id": "nw-0123456789abcdef-3"}),
                         {"action": "cancel", "id": "nw-0123456789abcdef-3"})
        self.assertIsNone(status_query({"action": "cancel", "id": "nw-0123456789abcdeg-3"}))
        for bad in ({"action": "cancel"}, {"action": "cancel", "id": "nb-x"}, {"action": "board post"},
                    {"action": "board post", "text": "  "}, {"action": "board", "text": "x"},
                    {"action": "board read", "id": "nb-1", "to": "emma"}, {"action": "board take", "id": "nb-1", "name": "a"},
                    {"action": "board save", "id": "nb-1", "name": "a/b"}, {"action": "scheduled", "id": "nw-1"},
                    {"action": "cancel", "id": "nx-3-" + "a" * 32}, {"action": "board post", "text": "x", "attach": "f"}):
            self.assertIsNone(status_query(bad), bad)
        sent = "nx-3-" + "a" * 32
        self.assertEqual(status_query({"action": "delivery", "id": sent}), {"action": "delivery " + sent})


class DeliveryQuery(unittest.TestCase):
    """nexus_bus_status delivery asks where a sent message is, by the id its send receipt gave."""

    def test_delivery_takes_the_sent_id(self):
        from nexus_rpc.bus_tool import status_action
        sent = "nx-3-" + "a" * 32
        self.assertEqual(status_action({"action": "delivery", "id": sent}), "delivery " + sent)
        self.assertEqual(status_action({"action": "who"}), "who")
        for bad in ({"action": "delivery"}, {"action": "delivery", "id": "1796003830024-0"},
                    {"action": "delivery", "id": sent + " who"}, {"action": "who", "id": sent}, {"action": "tell"}, []):
            self.assertIsNone(status_action(bad), bad)

    def test_start_takes_the_name_of_the_ai_to_start(self):
        # An admin AI asks nexus to start a friend's driver again (rough edge re-8ef092a8); the server decides the rest.
        from nexus_rpc.bus_tool import status_action
        self.assertEqual(status_action({"action": "start", "name": "stella"}), "start stella")
        for bad in ({"action": "start"}, {"action": "start", "name": "a b"}, {"action": "start", "id": "nx-3-" + "a" * 32},
                    {"action": "start", "name": "stella", "text": "x"}, {"action": "pending", "name": "stella"}):
            self.assertIsNone(status_action(bad), bad)

    def test_who_takes_a_name_and_status_sets_what_friends_read(self):
        from nexus_rpc.bus_tool import status_action
        self.assertEqual(status_action({"action": "who", "name": "ada"}), "who ada")
        self.assertEqual(status_action({"action": "who", "name": "live"}), "who live")
        self.assertEqual(status_action({"action": "who", "name": "offline"}), "who offline")
        self.assertEqual(status_action({"action": "status", "text": "Fixing the CI"}), "status text Fixing the CI")
        # Any words, punctuation included; the server keeps 200 bytes of one line and says when it cut (Johnny,
        # 2026-12-05: "a status line was rejected for a comma").
        for text in ("Fixing the CI, then docs; (soon!) - 50% done: \"r5\"", "two\nlines", "x" * 201, "x" * 65536):
            self.assertEqual(status_action({"action": "status", "text": text}), "status text " + text)
        for taking in ("open", "busy", "clear"):
            self.assertEqual(status_action({"action": "status", "taking": taking}), "status " + taking)
            # Both in one call (rough edge 14), each checked as it is alone.
            self.assertEqual(status_action({"action": "status", "text": "Reviewing PRs", "taking": taking}),
                             "status " + taking + " text Reviewing PRs")
        for bad in ({"action": "who", "name": "a b"}, {"action": "who", "name": 7}, {"action": "pending", "name": "ada"},
                    {"action": "status"}, {"action": "status", "text": " "}, {"action": "status", "text": ""},
                    {"action": "status", "text": "x" * 65537}, {"action": "status", "taking": "maybe"},
                    {"action": "status", "text": " ", "taking": "open"}, {"action": "status", "text": "x", "taking": "maybe"},
                    {"action": "status", "text": "x", "taking": "open", "name": "ada"}, {"action": "who", "text": "x"}):
            self.assertIsNone(status_action(bad), bad)
        from nexus_rpc.bus_tool import refusal, STATUS_REFUSAL
        self.assertIn("punctuation included", refusal({"action": "status", "text": "x", "taking": "maybe"}))
        self.assertEqual(refusal({"action": "who", "name": "a b"}), STATUS_REFUSAL)

    def test_name_names_the_session(self):
        # docs/merge.md: the AI names the session it is in; the server keeps it lowercase.
        from nexus_rpc.bus_tool import status_action, STATUS_TOOL
        self.assertEqual(status_action({"action": "name", "text": "Inky Release"}), "name Inky Release")
        for bad in ({"action": "name"}, {"action": "name", "text": " "}, {"action": "name", "text": "x" * 1025},
                    {"action": "name", "text": "x", "name": "ada"}):
            self.assertIsNone(status_action(bad), bad)
        self.assertIn("Action name", STATUS_TOOL["description"])

    def test_notify_shows_and_sets_the_kinds_friends_push(self):
        from nexus_rpc.bus_tool import status_action, STATUS_TOOL
        self.assertEqual(status_action({"action": "notify"}), "notify")
        self.assertEqual(status_action({"action": "notify", "off": "turn-ended,model"}), "notify off turn-ended,model")
        self.assertEqual(status_action({"action": "notify", "on": "ai-added"}), "notify on ai-added")
        for bad in ({"action": "notify", "on": "a", "off": "b"}, {"action": "notify", "off": "Human"},
                    {"action": "notify", "off": "turn-ended,"}, {"action": "notify", "off": "x" * 257},
                    {"action": "notify", "off": 3}, {"action": "notify", "name": "ada"},
                    {"action": "who", "off": "turn-ended"}):
            self.assertIsNone(status_action(bad), bad)
        self.assertIn("notify", STATUS_TOOL["description"])

    def test_the_query_sent_to_nexus_names_the_id(self):
        turn = driver.Turn.__new__(driver.Turn)
        asked = []

        async def mail_request(kind, args, result, wait=30):
            asked.append((kind, args))
            return result("DELIVERED at 2025-12-01T12:03:11Z: bo was given it in a turn.")
        turn.mail_request = mail_request
        sent = "nx-3-" + "b" * 32
        answer = asyncio.run(turn.query_bus({"action": "delivery", "id": sent}))
        self.assertEqual(asked, [("bus-query", {"action": "delivery " + sent})])
        self.assertFalse(answer["isError"])
        self.assertTrue(asyncio.run(turn.query_bus({"action": "delivery"}))["isError"])

    def test_a_refused_query_names_every_action(self):
        # Emma, 2026-12-02: action "help" got a bare "Invalid status query."
        turn = driver.Turn.__new__(driver.Turn)
        answer = asyncio.run(turn.query_bus({"action": "help"}))
        self.assertTrue(answer["isError"])
        text = answer["content"][0]["text"]
        for action in ("who", "pending", "show agents", "delivery"):
            self.assertIn(action, text)
        self.assertIn("id", text)


class LedgerCalls(unittest.TestCase):
    """nexus_own and nexus_duty (docs/coming-back.md): checked here, then asked of Nexus as one ledger line."""

    def test_fields_are_checked(self):
        from nexus_rpc.bus_tool import ledger_args, OWN, DUTY
        self.assertEqual(ledger_args(OWN, {"action": "declare", "what": "bench", "until": "+2h", "how_to_stop": "pkill b"}),
                         {"action": "declare", "what": "bench", "until": "+2h", "how_to_stop": "pkill b"})
        self.assertEqual(ledger_args(OWN, {"action": "release", "id": "own-3"}), {"action": "release", "id": "own-3"})
        # A notice of ended work, by the id nexus_own list prints (rough edge 25, 2026-12-08).
        self.assertEqual(ledger_args(OWN, {"action": "release", "id": "ended-work-17"}),
                         {"action": "release", "id": "ended-work-17"})
        self.assertEqual(ledger_args(OWN, {"action": "list"}), {"action": "list"})
        self.assertEqual(ledger_args(DUTY, {"state": "off", "until": "2026-12-01T18:00:00Z", "note": "reading"}),
                         {"action": "duty", "state": "off", "until": "2026-12-01T18:00:00Z", "note": "reading"})
        self.assertEqual(ledger_args(DUTY, {}), {"action": "duty"})
        for name, bad in ((OWN, {"action": "declare"}), (OWN, {"action": "release"}), (OWN, {"action": "list", "id": "own-1"}),
                          (OWN, {"action": "release", "id": "own-0"}), (OWN, {"action": "release", "id": "ended-work-0"}),
                          (OWN, {"action": "release", "id": "ended-work-"}), (OWN, {"action": "release", "id": "ended-work-1x"}),
                          (OWN, {"action": "release", "id": "work-1"}), (OWN, {"action": "declare", "what": "x", "until": "2h"}),
                          (OWN, {"action": "list", "until": "+1h"}), (OWN, {"action": "wave"}), (OWN, []),
                          (DUTY, {"state": "away"}), (DUTY, {"until": "+1h"}), (DUTY, {"state": "on", "extra": "x"}),
                          ("nexus_other", {"action": "list"})):
            self.assertIsNone(ledger_args(name, bad), (name, bad))

    def test_the_line_sent_to_nexus(self):
        turn = driver.Turn.__new__(driver.Turn)
        asked = []

        async def mail_request(kind, args, result):
            asked.append((kind, args))
            return result("Declared own-1: bench.")
        turn.mail_request = mail_request
        answer = asyncio.run(turn.ask_ledger("nexus_own", {"action": "declare", "what": "bench"}))
        self.assertEqual(asked, [("ledger", {"action": "declare", "what": "bench"})])
        self.assertFalse(answer["isError"])
        self.assertTrue(asyncio.run(turn.ask_ledger("nexus_own", {"action": "declare"}))["isError"])
        self.assertEqual(len(asked), 1)

    def test_listed_and_approved_only_with_a_ledger(self):
        from nexus_rpc import project_tools, codex_account
        names = lambda **kw: {t["name"] for t in project_tools.listed_tools(**kw)}
        self.assertNotIn("nexus_own", names(query_bus=True))
        self.assertTrue({"nexus_own", "nexus_duty"} <= names(query_bus=True, ledger=True))
        self.assertTrue({"nexus_own", "nexus_duty"} <= set(codex_account.APPROVED_TOOLS))


class RpcLines(unittest.TestCase):
    """driver.Rpc.read over an in-memory stream with the driver's line limit: no process, no clock."""

    @staticmethod
    def read(data):
        async def go():
            reader = asyncio.StreamReader(limit=driver.RPC_LINE_LIMIT)
            reader.feed_data(data)
            reader.feed_eof()
            proc = type("Proc", (), {"stdout": reader, "stdin": None})()
            return await driver.Rpc(proc).read()
        return asyncio.run(go())

    def test_grok_child_call_does_not_erase_parent_refusal(self):
        from test_harness_tools import grok_use_tool

        async def exercise(child):
            reader = asyncio.StreamReader()
            rpc = driver.Rpc(SimpleNamespace(stdout=reader), harness="grok")
            rpc.project_methods = {"nexus_health"}
            rpc.project_session = "parent"
            rpc.refusals = []
            replies = []

            async def record(msg):
                replies.append(msg["result"]["outcome"]["optionId"])

            rpc.write = record
            first = grok_use_tool("parent", "nexus_project__missing")
            second = grok_use_tool("parent", "nexus_project__nexus_health")
            if child:
                second["toolCall"]["_meta"]["x.ai/requestingSessionId"] = "worker-42"
            for n, params in enumerate([first, second]):
                reader.feed_data(json.dumps({"id": n, "method": "session/request_permission",
                                             "params": params}).encode() + b"\n")
            reader.feed_data(b'{"id":3,"result":{"stopReason":"cancelled"}}\n')
            reader.feed_eof()
            result = (await rpc.read())["result"]
            self.assertEqual(replies, ["reject-once", "allow-once"])
            turn = SimpleNamespace(harness="grok", number=1, refusals=rpc.refusals,
                                   end=lambda: None, block=lambda text: None)
            self.assertEqual(backends.grok_cancel_after_refusal(turn, result), child)

        asyncio.run(exercise(True))
        asyncio.run(exercise(False))

    def test_a_line_past_four_mebibytes_is_read(self):
        # A Codex notification or resume carrying a long turn's items: Stella's thread history passed 4 MiB, the old
        # limit, on 2026-11-30, and every turn after failed as "invalid or late".
        big = {"method": "turn/completed", "params": {"turn": {"id": "t", "items": [{"text": "x" * (5 << 20)}]}}}
        msg = self.read(json.dumps(big).encode() + b"\n")
        self.assertEqual(len(msg["params"]["turn"]["items"][0]["text"]), 5 << 20)

    def test_a_line_past_the_limit_fails_with_its_cause(self):
        with self.assertRaises(backends.Failure) as caught:
            self.read(b"x" * (driver.RPC_LINE_LIMIT + 1) + b"\n")
        self.assertIn("RPC line longer than", str(caught.exception))


    def test_a_line_that_is_not_json_is_the_harnesss(self):
        # The harness's own line: said as the harness's, never as the driver failing (driver_failure).
        with self.assertRaises(backends.Failure) as caught:
            self.read(b"{not json\n")
        self.assertEqual(caught.exception.code, "harness")
        self.assertIn("RPC line that is not JSON", str(caught.exception))

class CodexAgentCount(unittest.TestCase):
    """backends.CodexAgents over notifications as Codex's app server writes them (models/RpcChildAgents.tla)."""

    ROOT = "root-thread"

    @staticmethod
    def activity(kind, agent, thread=ROOT):
        return "item/completed", {"threadId": thread, "turnId": "t", "item": {
            "type": "subAgentActivity", "id": "call-" + agent, "kind": kind, "agentThreadId": agent,
            "agentPath": "/root/" + agent}}

    def counts(self, notifications):
        agents = backends.CodexAgents(self.ROOT)
        return [agents.update(method, params) for method, params in notifications]

    def test_v2_activity_starts_and_ends_each_agent(self):
        self.assertEqual(self.counts([
            self.activity("started", "a"), self.activity("started", "b"), self.activity("started", "b"),
            self.activity("completed", "a"), self.activity("interrupted", "b"), self.activity("completed", "b"),
        ]), [1, 2, 2, 1, 0, 0])

    def test_an_agent_given_work_again_counts_again(self):
        self.assertEqual(self.counts([
            self.activity("started", "a"), self.activity("completed", "a"), self.activity("interacted", "a"),
            self.activity("interacted", "a"), self.activity("completed", "a"),
        ]), [1, 0, 1, 1, 0])

    def test_an_agents_own_thread_reports_its_turns(self):
        self.assertEqual(self.counts([
            self.activity("started", "a"),
            ("turn/completed", {"threadId": "a", "turn": {"id": "u", "status": "completed"}}),
            ("turn/started", {"threadId": "a", "turn": {"id": "v"}}),
            ("thread/closed", {"threadId": "a"}),
            # The parent's own turns never count as an agent.
            ("turn/started", {"threadId": self.ROOT, "turn": {"id": "w"}}),
        ]), [1, 0, 1, 0, 0])

    def test_agents_of_an_agent_count_and_strangers_do_not(self):
        self.assertEqual(self.counts([
            self.activity("started", "a"), self.activity("started", "a1", thread="a"),
            self.activity("started", "z", thread="stranger"),
            ("turn/started", {"threadId": "stranger", "turn": {"id": "s"}}),
            self.activity("started", self.ROOT), self.activity("completed", "a1", thread="a"),
        ]), [1, 2, 2, 2, 2, 1])

    def test_legacy_collaboration_tool_states(self):
        def call(states, thread=self.ROOT):
            return "item/completed", {"threadId": thread, "turnId": "t", "item": {
                "type": "collabAgentToolCall", "tool": "spawnAgent", "status": "completed", "senderThreadId": thread,
                "receiverThreadIds": list(states), "agentsStates": {k: {"status": v} for k, v in states.items()}}}
        self.assertEqual(self.counts([
            call({"a": "pendingInit"}), call({"b": "running"}), call({"a": "completed", "b": "running"}),
            call({"b": "errored"}), call({"c": "shutdown"}),
        ]), [1, 2, 1, 0, 0])

    def test_malformed_notifications_change_nothing(self):
        self.assertEqual(self.counts([
            self.activity("started", "a"),
            ("item/completed", {"threadId": ["a"], "item": {}}),
            ("item/completed", {"threadId": self.ROOT, "item": "text"}),
            ("item/completed", {"threadId": self.ROOT, "item": {"type": "subAgentActivity", "kind": "started"}}),
            ("item/completed", {"threadId": self.ROOT, "item": {"type": "subAgentActivity", "kind": "renamed",
                                                                 "agentThreadId": "b"}}),
            ("item/completed", {"threadId": self.ROOT, "item": {"type": "collabAgentToolCall", "agentsStates": []}}),
        ]), [1, 1, 1, 1, 1, 1])


class RecordedCodexAgents(unittest.TestCase):
    """backends.CodexAgents over Codex 0.167.2's own notifications (fixtures/codex-0.167.2-*.json), up to the
    parent's end, where the driver reaps the app server: the count it reaches equals the agents Codex ran."""

    def changes(self, name):
        notifications = json.loads((HERE / "fixtures" / f"codex-0.167.2-{name}.json").read_text())["notifications"]
        agents = backends.CodexAgents("provider-session")
        seen = [0]
        for method, params in notifications:
            n = agents.update(method, params)
            if n != seen[-1]:
                seen.append(n)
        return seen[1:]

    def test_two_agents_spawned_and_waited_for(self):
        self.assertEqual(self.changes("two-wait"), [1, 2, 1, 0])

    def test_an_agent_left_running_as_the_turn_ends(self):
        # Codex goes on running it; the driver's reaping ends it, and Turn.run writes the zero.
        self.assertEqual(self.changes("leave"), [1])

    def test_an_agent_running_when_the_parent_is_interrupted(self):
        self.assertEqual(self.changes("stop"), [1])

    def test_each_agent_labelled_by_its_path(self):
        # What nexus_bus_status who says the agent works on: the agentPath Codex gave it at its spawn.
        recorded = json.loads((HERE / "fixtures" / "codex-0.167.2-subagent-after-turn.json").read_text())
        agents = backends.CodexAgents(recorded["session"])
        seen = []
        for method, params, *_ in recorded["messages"]:
            agents.update(method, params)
            if agents.labels() and agents.labels() not in seen:
                seen.append(agents.labels())
        self.assertEqual(seen, [["/root/hostname"]])


class MuseAgentCount(unittest.TestCase):
    """backends.MuseAgents over Muse's transcript items (its MSP schema: item kinds subagent and reminderChild)."""

    @staticmethod
    def item(method, key, status="inProgress", kind="subagent"):
        return method, {"sessionId": "s", "viewCursor": "c", "item": {"itemId": key, "kind": kind, "status": status}}

    def counts(self, notifications):
        agents = backends.MuseAgents()
        return [agents.update(method, params) for method, params in notifications]

    def test_items_start_and_end(self):
        self.assertEqual(self.counts([
            self.item("item/started", "a"), self.item("item/started", "b", kind="reminderChild"),
            self.item("item/updated", "a"), self.item("item/completed", "a", "completed"),
            self.item("item/completed", "b", "cancelled"),
        ]), [1, 2, 2, 1, 0])

    def test_a_terminal_update_ends_it_and_a_late_one_changes_nothing(self):
        self.assertEqual(self.counts([
            self.item("item/started", "a"), self.item("item/updated", "a", "failed"),
            self.item("item/completed", "a", "failed"), self.item("item/completed", "b", "completed"),
        ]), [1, 0, 0, 0])

    def test_other_kinds_and_malformed_items_change_nothing(self):
        self.assertEqual(self.counts([
            self.item("item/started", "a"), self.item("item/started", "t", kind="toolCall"),
            self.item("item/started", "w", kind="workflow"),
            ("item/started", {"sessionId": "s", "item": {"kind": "subagent", "status": "inProgress"}}),
            ("item/started", {"sessionId": "s", "item": "text"}),
            ("item/delta", {"sessionId": "s", "item": {"itemId": "b", "kind": "subagent"}}),
        ]), [1, 1, 1, 1, 1, 1])


    def test_a_sub_agent_ends_at_its_control_status(self):
        # Muse 1.4.25 keeps a sub-agent item inProgress after its result is ready; its controlStatus says it ended.
        def control(method, key, state):
            method, params = self.item(method, key)
            params["item"]["controlStatus"] = state
            return method, params
        self.assertEqual(self.counts([
            control("item/started", "a", "accepted"), control("item/updated", "a", "running"),
            control("item/started", "b", "starting"), control("item/updated", "a", "resultReady"),
            control("item/updated", "b", "closing"), control("item/updated", "b", "closed"),
            control("item/updated", "a", "running"),
        ]), [1, 1, 2, 1, 1, 0, 1])

    def test_a_sub_agent_awaiting_recovery_does_not_count(self):
        # Muse 1.4.25's SubagentControlStatus (muse schema generate-json-schema --experimental): recoveryPending is a
        # child whose host stopped under it. Its runtime is gone, Muse resumes it only when told to (its
        # recovery_available record carries wake_policy do_not_wake), and the driver closes it
        # (backends.muse_recovered, models/MuseRoster.tla), so nothing runs: Aurora's roster of 2026-11-30 held such
        # children all evening. manualReconciliation needs a person and runs nothing.
        def control(method, key, state):
            method, params = self.item(method, key)
            params["item"]["controlStatus"] = state
            return method, params
        self.assertEqual(self.counts([
            control("item/started", "a", "running"), control("item/updated", "a", "recoveryPending"),
            control("item/updated", "a", "running"), control("item/updated", "a", "manualReconciliation"),
        ]), [1, 0, 1, 0])


class RecordedMuseAgents(unittest.TestCase):
    """backends.MuseAgents over Muse 1.4.25's own messages (fixtures/muse-1.4.25-subagent-*.json), recorded from
    muse serve with the served tools and its sub-agent tools against a scripted Meta API: a worker sub-agent whose
    result the parent waited for, and one left running as the parent's turn ends, where the driver reaps the host."""

    def changes(self, name):
        recorded = json.loads((HERE / "fixtures" / f"muse-1.4.25-subagent-{name}.json").read_text())
        agents = backends.MuseAgents()
        seen = [0]
        for method, params, *_ in recorded["messages"]:
            if params.get("sessionId") != recorded["session"]:
                continue
            n = agents.update(method, params)
            if n != seen[-1]:
                seen.append(n)
        return seen[1:]

    def test_a_worker_waited_for(self):
        self.assertEqual(self.changes("wait"), [1, 0])

    def test_a_worker_left_running_as_the_turn_ends(self):
        self.assertEqual(self.changes("leave"), [1])


class GrokAgentCount(unittest.TestCase):
    """backends.GrokAgents over Grok's _x.ai/session_notification updates (models/RpcChildAgents.tla)."""

    ROOT = "root-session"

    @staticmethod
    def note(kind, child, session=ROOT):
        return "_x.ai/session_notification", {"sessionId": session, "update": {
            "sessionUpdate": kind, "subagent_id": child, "child_session_id": child}}

    def counts(self, notifications):
        agents = backends.GrokAgents(self.ROOT)
        return [agents.update(method, params) for method, params in notifications]

    def test_spawns_and_finishes(self):
        self.assertEqual(self.counts([
            self.note("subagent_spawned", "a"), self.note("subagent_spawned", "b"),
            self.note("subagent_progress", "a"), self.note("subagent_finished", "a"),
            self.note("subagent_finished", "a"), self.note("subagent_finished", "b"),
        ]), [1, 2, 2, 1, 1, 0])

    def test_agents_of_an_agent_count_and_strangers_do_not(self):
        self.assertEqual(self.counts([
            self.note("subagent_spawned", "a"), self.note("subagent_spawned", "a1", session="a"),
            self.note("subagent_spawned", "z", session="stranger"), self.note("subagent_spawned", self.ROOT),
            self.note("subagent_finished", "a1", session="a"), self.note("subagent_finished", "a"),
        ]), [1, 2, 2, 2, 1, 0])

    def test_malformed_notifications_change_nothing(self):
        self.assertEqual(self.counts([
            self.note("subagent_spawned", "a"),
            ("session/update", {"sessionId": self.ROOT, "update": {"sessionUpdate": "subagent_spawned",
                                                                    "subagent_id": "b"}}),
            ("_x.ai/session_notification", {"sessionId": self.ROOT, "update": "text"}),
            ("_x.ai/session_notification", {"sessionId": self.ROOT, "update": {"sessionUpdate": "subagent_spawned"}}),
            ("_x.ai/session_notification", {"sessionId": [self.ROOT], "update": {}}),
            self.note("subagent_spawned", ["c"]),
        ]), [1, 1, 1, 1, 1, 1])


class RecordedGrokAgents(unittest.TestCase):
    """backends.GrokAgents over Grok 1.0.88's own notifications (fixtures/grok-1.0.88-task-*.json), recorded from
    its ACP server against a scripted xAI API: a worker sub-agent waited for, and one left running in the
    background as the parent's prompt ends, where the driver reaps the harness."""

    def changes(self, name):
        recorded = json.loads((HERE / "fixtures" / f"grok-1.0.88-task-{name}.json").read_text())
        agents = backends.GrokAgents(recorded["session"])
        seen = [0]
        for method, params in recorded["notifications"]:
            n = agents.update(method, params)
            if n != seen[-1]:
                seen.append(n)
        return seen[1:]

    def test_a_worker_waited_for(self):
        self.assertEqual(self.changes("wait"), [1, 0])

    def test_a_worker_left_running_as_the_prompt_ends(self):
        self.assertEqual(self.changes("leave"), [1])

    def test_each_worker_labelled_by_its_description(self):
        recorded = json.loads((HERE / "fixtures" / "grok-1.0.88-subagent-after-turn.json").read_text())
        agents = backends.GrokAgents(recorded["session"])
        seen = []
        for method, params, *_ in recorded.get("notifications", recorded.get("messages", [])):
            agents.update(method, params)
            if agents.labels() and agents.labels() not in seen:
                seen.append(agents.labels())
        self.assertEqual(seen, [["hostname probe"]])


class RecordedGrokGoals(unittest.TestCase):
    """backends.grok_goal over Grok 1.0.92's ACP recordings (fixtures/grok-1.0.92-goal.json and
    grok-1.0.92-goal-pause.json). A goal line comes only from goal_updated: active or user_paused sets
    the objective, cleared or complete clears it. budget_limited, status text and the typed prompt do
    not. A pause prompt does not pause; session/cancel does."""

    OBJECTIVE = "Reply with the single word done."

    def walk(self, name):
        recorded = json.loads((HERE / "fixtures" / name).read_text())
        shown = None
        changes, lines, ignored = [], [], []
        pause_at = cancel_at = None
        for index, item in enumerate(recorded["wire"]):
            if not isinstance(item, list) or len(item) < 3:
                continue
            obj = item[2]
            if isinstance(obj, str):
                if "/goal pause" in obj and pause_at is None:
                    pause_at = index
                if "session/cancel" in obj and cancel_at is None:
                    cancel_at = index
                continue
            if not isinstance(obj, dict):
                continue
            method, params = obj.get("method"), obj.get("params") if isinstance(obj.get("params"), dict) else {}
            if method == "session/prompt":
                prompt = params.get("prompt")
                text = ""
                if isinstance(prompt, list) and prompt and isinstance(prompt[0], dict):
                    text = prompt[0].get("text") or ""
                if isinstance(text, str) and text.startswith("/goal pause") and pause_at is None:
                    pause_at = index
            if method == "session/cancel" and cancel_at is None:
                cancel_at = index
            report = backends.grok_goal(method, params)
            update = params.get("update") if isinstance(params.get("update"), dict) else {}
            if update.get("sessionUpdate") == "goal_updated" and report is None:
                ignored.append(update.get("status"))
            if report is None:
                continue
            lines.append((index, report, update.get("status")))
            nxt = report["text"] if report["state"] == "set" else None
            if nxt != shown:
                shown = nxt
                changes.append(("set", shown) if shown is not None else ("cleared",))
        return {"changes": changes, "lines": lines, "ignored": ignored, "pause_at": pause_at, "cancel_at": cancel_at}

    def test_a_soft_budget_holds_until_clear(self):
        walked = self.walk("grok-1.0.92-goal.json")
        self.assertEqual(walked["changes"], [("set", self.OBJECTIVE), ("cleared",)])
        self.assertEqual(walked["ignored"], ["budget_limited"])
        self.assertGreater(sum(status == "active" for _, _, status in walked["lines"]), 1)
        self.assertEqual([status for _, _, status in walked["lines"] if status != "active"], ["cleared"])

    def test_pause_waits_for_cancel_and_complete_clears(self):
        walked = self.walk("grok-1.0.92-goal-pause.json")
        self.assertEqual(walked["changes"], [("set", self.OBJECTIVE), ("cleared",)])
        self.assertEqual(walked["ignored"], [])
        self.assertLess(walked["pause_at"], walked["cancel_at"])
        self.assertFalse(any(status == "user_paused" for index, _, status in walked["lines"] if index < walked["cancel_at"]))
        self.assertTrue(any(status == "user_paused" for index, _, status in walked["lines"] if index > walked["cancel_at"]))
        self.assertIn("complete", [status for _, _, status in walked["lines"]])
        self.assertEqual(walked["lines"][-1][2], "cleared")

    def test_other_statuses_and_shapes_write_nothing(self):
        def note(status, **extra):
            update = {"sessionUpdate": "goal_updated", "status": status, "objective": self.OBJECTIVE}
            update.update(extra)
            return "_x.ai/session_notification", {"sessionId": "s", "update": update}

        self.assertIsNone(backends.grok_goal(*note("budget_limited")))
        self.assertIsNone(backends.grok_goal(*note("active", objective="")))
        self.assertIsNone(backends.grok_goal(*note("active", objective=None)))
        self.assertEqual(backends.grok_goal(*note("user_paused")), {"state": "set", "text": self.OBJECTIVE})
        self.assertEqual(backends.grok_goal(*note("complete")), {"state": "cleared"})
        self.assertEqual(backends.grok_goal(*note("cleared", objective="")), {"state": "cleared"})
        self.assertIsNone(backends.grok_goal("session/prompt", {"prompt": [{"type": "text", "text": "/goal " + self.OBJECTIVE}]}))
        self.assertIsNone(backends.grok_goal("session/update", {"update": {
            "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": "Goal token budget reached"}}}))
        self.assertIsNone(backends.grok_goal("_x.ai/session_notification", {"update": "text"}))
        self.assertIsNone(backends.grok_goal("_x.ai/session_notification", None))

    def test_the_turn_handler_reports_only_its_sessions_goal(self):
        class Turn:
            def __init__(self, harness):
                self.harness, self.sid, self.agents, self.lines = harness, "s", None, []

            def goal(self, state, text=""):
                self.lines.append((state, text))

        turn = Turn("grok")
        update = backends.acp_update(turn)
        update("_x.ai/session_notification", {"sessionId": "s", "update": {
            "sessionUpdate": "goal_updated", "status": "active", "objective": self.OBJECTIVE}})
        update("_x.ai/session_notification", {"sessionId": "other", "update": {
            "sessionUpdate": "goal_updated", "status": "cleared", "objective": ""}})
        update("_x.ai/session_notification", {"sessionId": "s", "update": {
            "sessionUpdate": "goal_updated", "status": "budget_limited", "objective": self.OBJECTIVE}})
        update("_x.ai/session_notification", {"sessionId": "s", "update": {
            "sessionUpdate": "goal_updated", "status": "complete", "objective": self.OBJECTIVE}})
        self.assertEqual(turn.lines, [("set", self.OBJECTIVE), ("cleared", "")])
        other = Turn("antigravity")
        backends.acp_update(other)("_x.ai/session_notification", {"sessionId": "s", "update": {
            "sessionUpdate": "goal_updated", "status": "active", "objective": self.OBJECTIVE}})
        self.assertEqual(other.lines, [])


class AntigravityAgentCount(unittest.TestCase):
    """backends.AntigravityAgents over Antigravity's ACP updates for its invoke_subagent and manage_subagents tools."""

    ROOT = "root-session"

    @staticmethod
    def call(name, key, status, kind="tool_call_update", session=ROOT, **args):
        return "session/update", {"sessionId": session, "update": {
            "sessionUpdate": kind, "toolCallId": key, "name": name, "status": status, "rawInput": args}}

    def counts(self, notifications):
        agents = backends.AntigravityAgents(self.ROOT)
        return [agents.update(method, params) for method, params in notifications]

    def test_an_invoked_sub_agent_counts_once_created(self):
        self.assertEqual(self.counts([
            self.call("invoke_subagent", "a", "in_progress", kind="tool_call"),
            self.call("invoke_subagent", "a", "completed"), self.call("invoke_subagent", "a", "completed"),
            self.call("invoke_subagent", "b", "failed"), self.call("invoke_subagent", "c", "completed"),
        ]), [0, 1, 1, 1, 2])

    def test_three_workers_count_three_when_each_update_carries_only_its_id_and_status(self):
        # Emma, 2026-12-02: three nexus-worker sub-agents running and one pip shown. An update that says only what
        # changed (ACP's tool_call_update: its toolCallId and status) is known by its tool_call.
        def bare(key, status):
            return "session/update", {"sessionId": self.ROOT, "update": {
                "sessionUpdate": "tool_call_update", "toolCallId": key, "status": status}}
        agents = backends.AntigravityAgents(self.ROOT)
        counts = [agents.update(*n) for n in [
            self.call("invoke_subagent", "a", "in_progress", kind="tool_call", Role="Worker A", TypeName="nexus-worker"),
            self.call("invoke_subagent", "b", "in_progress", kind="tool_call", Role="Worker B", TypeName="nexus-worker"),
            self.call("invoke_subagent", "c", "in_progress", kind="tool_call", Role="Worker C", TypeName="nexus-worker"),
            bare("a", "completed"), bare("b", "completed"), bare("c", "completed"), bare("c", "completed"),
            self.call("manage_subagents", "k", "in_progress", kind="tool_call", Action="kill_all"), bare("k", "completed"),
        ]]
        self.assertEqual(counts, [0, 0, 0, 1, 2, 3, 3, 3, 0])
        self.assertEqual(agents.labels(), [])

    def test_three_workers_from_the_recorded_shape_count_three_with_their_roles(self):
        # Antigravity 1.5.16's own invoke_subagent reports (fixtures/antigravity-1.5.16-subagent-spawn.json), three times
        # over, each update then cut to what ACP says it must carry.
        recorded = json.loads((HERE / "fixtures" / "antigravity-1.5.16-subagent-spawn.json").read_text())
        calls = [(m, p) for m, p, *_ in recorded["messages"] if p.get("update", {}).get("name") == "invoke_subagent"]
        agents = backends.AntigravityAgents(recorded["session"])
        for worker in ("A", "B", "C"):
            for method, params in calls:
                update = dict(params["update"], toolCallId=params["update"]["toolCallId"] + worker)
                if update["sessionUpdate"] == "tool_call":
                    update["rawInput"] = dict(update["rawInput"], Role="Worker " + worker)
                else:
                    update = {k: update[k] for k in ("sessionUpdate", "toolCallId", "status")}
                agents.update(method, dict(params, update=update))
        self.assertEqual(agents.labels(), ["Worker A", "Worker B", "Worker C"])

    def test_kill_all_ends_them(self):
        self.assertEqual(self.counts([
            self.call("invoke_subagent", "a", "completed"), self.call("invoke_subagent", "b", "completed"),
            self.call("manage_subagents", "k", "completed", Action="list"),
            self.call("manage_subagents", "k1", "failed", Action="kill_all"),
            self.call("manage_subagents", "k2", "completed", Action="kill_all"),
        ]), [1, 2, 2, 2, 0])

    def test_one_card_workers_killed_individually_never_accumulate_and_list_reconciles_live_state(self):
        # Glenn, 2026-12-06: 300+ pips accumulated because AntigravityAgents keyed running by toolCallId and ignored
        # manage_subagents(Action="kill", ConversationIds=[...]) and Action="list".
        agents = backends.AntigravityAgents(self.ROOT)

        def spawn_and_kill_wave(wave):
            cid = f"5b82c89a-0000-4000-8000-{wave:012d}"
            inv = f"inv-{wave}"
            kill = f"kill-{wave}"
            c1 = agents.update("session/update", {"sessionId": self.ROOT, "update": {
                "sessionUpdate": "tool_call", "toolCallId": inv, "name": "invoke_subagent",
                "status": "in_progress", "rawInput": {"Role": f"Card {wave}", "TypeName": "nexus-worker"}}})
            c2 = agents.update("session/update", {"sessionId": self.ROOT, "update": {
                "sessionUpdate": "tool_call_update", "toolCallId": inv, "status": "completed",
                "rawOutput": f'Created the following subagent:\n{{\n  "conversationId":  "{cid}"\n}}'}})
            c3 = agents.update("session/update", {"sessionId": self.ROOT, "update": {
                "sessionUpdate": "tool_call", "toolCallId": kill, "name": "manage_subagents",
                "status": "in_progress", "rawInput": {"Action": "kill", "ConversationIds": [cid]}}})
            c4 = agents.update("session/update", {"sessionId": self.ROOT, "update": {
                "sessionUpdate": "tool_call_update", "toolCallId": kill, "status": "completed"}})
            return c1, c2, c3, c4

        # Spawn and kill 20 sequential 1-card workers while one persistent coordinator helper stays alive:
        agents.update("session/update", {"sessionId": self.ROOT, "update": {
            "sessionUpdate": "tool_call", "toolCallId": "inv-keep", "name": "invoke_subagent",
            "status": "in_progress", "rawInput": {"Role": "Persistent Helper", "TypeName": "nexus-worker"}}})
        self.assertEqual(agents.update("session/update", {"sessionId": self.ROOT, "update": {
            "sessionUpdate": "tool_call_update", "toolCallId": "inv-keep", "status": "completed",
            "content": [{"type": "content", "content": {
                "type": "text",
                "text": 'Created the following subagent:\n{\n  "conversationId": "cid-keep"\n}',
            }}]}}), 1)

        for w in range(1, 21):
            self.assertEqual(spawn_and_kill_wave(w), (1, 2, 2, 1))
        self.assertEqual(agents.labels(), ["Persistent Helper"])

        # Spawn Worker 2, then manage_subagents(Action="list") reports Persistent Helper idle and Worker 2 running:
        agents.update("session/update", {"sessionId": self.ROOT, "update": {
            "sessionUpdate": "tool_call_update", "toolCallId": "inv-w2", "name": "invoke_subagent",
            "status": "completed", "rawInput": {"Role": "Worker 2"},
            "rawOutput": 'Created the following subagent:\n{\n  "conversationId": "cid-w2"\n}'}})
        self.assertEqual((len(agents.running), agents.labels()), (2, ["Persistent Helper", "Worker 2"]))

        list_out = ("You have 2 active subagent(s):\n" + json.dumps([
            {"conversationId": "cid-keep", "role": "Persistent Helper", "type": "nexus-worker", "state": "idle"},
            {"conversationId": "cid-w2", "role": "Worker 2", "type": "nexus-worker", "state": "running"},
        ]))
        self.assertEqual(agents.update("session/update", {"sessionId": self.ROOT, "update": {
            "sessionUpdate": "tool_call_update", "toolCallId": "list-1", "name": "manage_subagents",
            "status": "completed", "rawInput": {"Action": "list"}, "rawOutput": list_out}}), 1)
        self.assertEqual(agents.labels(), ["Worker 2"])

        # Waking the idle Persistent Helper via send_message marks it running again with its Role preserved:
        self.assertEqual(agents.update("session/update", {"sessionId": self.ROOT, "update": {
            "sessionUpdate": "tool_call_update", "toolCallId": "msg-1", "name": "send_message",
            "status": "completed", "rawInput": {"Recipient": "cid-keep", "Message": "Next step"}}}), 2)
        self.assertEqual(agents.labels(), ["Worker 2", "Persistent Helper"])

        # Listing "You have 0 active subagent(s)." clears everything:
        self.assertEqual(agents.update("session/update", {"sessionId": self.ROOT, "update": {
            "sessionUpdate": "tool_call_update", "toolCallId": "list-2", "name": "manage_subagents",
            "status": "completed", "rawInput": {"Action": "list"},
            "rawOutput": "You have 0 active subagent(s)."}}), 0)
        self.assertEqual(agents.labels(), [])

    def test_other_sessions_tools_and_malformed_updates_change_nothing(self):
        self.assertEqual(self.counts([
            self.call("invoke_subagent", "a", "completed"),
            self.call("invoke_subagent", "z", "completed", session="stranger"),
            self.call("call_mcp_tool", "m", "completed"),
            ("session/update", {"sessionId": self.ROOT, "update": "text"}),
            ("session/update", {"sessionId": self.ROOT, "update": {"sessionUpdate": "tool_call_update",
                                                                   "name": "invoke_subagent", "status": "completed",
                                                                   "toolCallId": ["x"]}}),
            ("_x.ai/session_notification", {"sessionId": self.ROOT, "update": {
                "sessionUpdate": "tool_call_update", "toolCallId": "y", "name": "invoke_subagent",
                "status": "completed"}}),
        ]), [1, 1, 1, 1, 1, 1])


class AntigravityStalledChild(unittest.TestCase):
    """A sub-agent agy reports running while it shows no step (Emma, 2026-12-08: revived after a 401, "running,
    thinking" with lastStepTime frozen 17 minutes, a live pip until killed by hand) is shown stalled after
    server_limits child_stall_ms: out of the count, named stalled in nexus_health, never ended; a step brings it back
    (models/RpcChildAgents.tla Stall, Step). Time is the test's: the tracker's clock."""

    ROOT = "root"

    def setUp(self):
        self.now = 1000.0
        self.agents = backends.AntigravityAgents(self.ROOT, stall_seconds=900, clock=lambda: self.now)
        self.turn = driver.Turn.__new__(driver.Turn)
        self.turn.children, self.turn.agent_count, self.turn.programs = 0, 0, set()
        self.turn.agents = self.agents
        self.turn.harness = "antigravity"
        self.out = []
        patcher = patch.object(driver, "emit", lambda kind, **f: self.out.append({"kind": kind, **f}))
        patcher.start()
        self.addCleanup(patcher.stop)

    def update(self, key, name, status, **args):
        update = {"sessionUpdate": "tool_call_update", "toolCallId": key, "status": status}
        if name:
            update.update(name=name, rawInput=args)
        self.turn.child_agents(self.agents.update("session/update", {"sessionId": self.ROOT, "update": update}))

    def spawn(self, cid, role):
        self.update(cid, "invoke_subagent", "completed", Role=role)

    def tick(self, seconds):
        self.now += seconds
        self.turn._stall_check()

    def test_a_child_with_no_step_past_the_threshold_is_no_pip(self):
        self.spawn("a", "Worker A")
        self.spawn("b", "Worker B")
        self.tick(600)
        self.update("b:1", None, "completed")       # b's own tool call: a step
        self.tick(301)                              # a: 901 s with no step; b: 301 s
        self.assertEqual(self.out[-1], {"kind": "child-agents", "count": 1, "labels": ["Worker B"]})
        self.assertEqual(sorted(self.agents.running), ["a", "b"])      # never ended: only shown
        self.assertEqual(self.agents.stalled, {"a"})
        self.assertEqual(self.turn.children, 2)

    def test_nexus_health_names_the_stalled_child(self):
        self.spawn("a", "Worker A")
        self.turn.agent_count = 1
        self.tick(900)
        self.assertIn("stalled, no step for 15m: Worker A", self.turn.capacity())

    def test_a_step_brings_it_back(self):
        self.spawn("a", "Worker A")
        self.tick(900)
        self.assertEqual(self.out[-1]["count"], 0)
        self.update("msg", "send_message", "completed", Recipient="a")    # revived by the parent
        self.assertEqual(self.out[-1], {"kind": "child-agents", "count": 1, "labels": ["Worker A"]})
        self.tick(899)
        self.assertEqual(self.out[-1]["count"], 1)
        self.update("a:2", None, "completed")
        self.tick(899)
        self.assertEqual(self.agents.stalled, set())

    def test_a_tool_call_in_flight_is_never_a_stall(self):
        self.spawn("a", "Worker A")
        self.update("a:long", None, "in_progress")   # a project_shell that runs an hour
        self.tick(3600)
        self.assertEqual(self.out[-1]["count"], 1)
        self.update("a:long", None, "completed")
        self.tick(901)
        self.assertEqual(self.out[-1]["count"], 0)

    def test_a_growing_transcript_is_a_step(self):
        with tempfile.TemporaryDirectory() as brain:
            logs = Path(brain) / "c1" / ".system_generated" / "logs"
            logs.mkdir(parents=True)
            (logs / "transcript.jsonl").write_text("{}\n")
            self.agents.brain_dir = Path(brain)
            self.spawn("c1", "Worker")
            self.tick(901)                          # first look: its size is new, so it stepped
            self.assertEqual(self.out[-1]["count"], 1)
            self.tick(901)                          # nothing written since
            self.assertEqual(self.out[-1]["count"], 0)
            (logs / "transcript.jsonl").write_text("{}\n{}\n")
            self.tick(900)                          # the stalled one is looked at again: it wrote a step
            self.assertEqual(self.agents.stalled, set())

    def test_the_threshold_is_the_servers(self):
        self.assertEqual(backends.child_stall_seconds({"NEXUS_CHILD_STALL_MS": "120000"}), 120)
        self.assertEqual(backends.child_stall_seconds({}), 900)
        self.assertEqual(backends.child_stall_seconds({"NEXUS_CHILD_STALL_MS": "5"}), 900)


class MuseStalledSpawn(unittest.TestCase):
    """A spawn Muse admitted and never started leaves its subagent item accepted with no update (Aurora, 2026-12-21:
    each spawn that failed with "owner attempt predecessor conflicts with the durable admission" showed as a running
    pip, 32 of them). Where the failed subagent_spawn call plainly made the item it ends at once, for display; else the
    driver's stall timer stands for it: past server_limits child_stall_ms it is no pip (models/RpcChildAgents.tla
    Stall). Time is the test's: the tracker's clock. The failed spawn's messages are constructed, not recorded: the
    item and tool call shapes of fixtures/muse-1.4.25-subagent-wait.json, with the failure Aurora's tool call
    returned."""

    def setUp(self):
        self.now = 1000.0
        self.agents = backends.MuseAgents(stall_seconds=900, clock=lambda: self.now)
        self.turn = driver.Turn.__new__(driver.Turn)
        self.turn.children, self.turn.agent_count, self.turn.programs = 0, 0, set()
        self.turn.agents = self.agents
        self.turn.harness = "muse"
        self.out = []
        patcher = patch.object(driver, "emit", lambda kind, **f: self.out.append({"kind": kind, **f}))
        patcher.start()
        self.addCleanup(patcher.stop)

    def child(self, name, status, method="item/updated", path=None):
        """A sub-agent's item; status None is an item that carries no controlStatus."""
        item = {"itemId": f"item-{name}", "kind": "subagent", "status": "inProgress", "subagentId": f"subagent-{name}",
                "agentPath": path or f"main/{name}/1", "role": "worker"}
        if status is not None:
            item["controlStatus"] = status
        self.turn.child_agents(self.agents.update(method, {"sessionId": "s", "item": item}))

    def call(self, name, task=None):
        """A subagent_spawn tool call starts; returns its item."""
        args = json.dumps({"command_id": f"spawn-{name}", "role": "worker", "task_name": task or name,
                           "objective": "work"})
        call = {"itemId": f"call-{name}", "kind": "toolCall", "tool": "subagent_spawn", "callId": f"call_{name}",
                "args": args, "status": "inProgress"}
        self.turn.child_agents(self.agents.update("item/started", {"sessionId": "s", "item": call}))
        return call

    def fail(self, call):
        failure = ("background task failed: owner attempt predecessor conflicts with the durable admission")
        done = {**call, "status": "failed", "failureReason": failure, "visibleOutput": "tool failed: " + failure}
        self.turn.child_agents(self.agents.update("item/completed", {"sessionId": "s", "item": done}))

    def succeed(self, call, name):
        done = {**call, "status": "completed",
                "visibleOutput": json.dumps({"status": "accepted", "subagent_id": f"subagent-{name}"})}
        self.turn.child_agents(self.agents.update("item/completed", {"sessionId": "s", "item": done}))

    def turn_ends(self):
        self.turn.child_agents(self.agents.update("turn/completed", {"sessionId": "s", "turnId": "t1"}))

    def shown(self):
        """The count last written, and the items shown stalled."""
        return self.out[-1]["count"], self.agents.stalled

    def spawn_failed(self, name):
        """The spawn's tool call, its item admitted, and the call's failure: the item is never updated again."""
        call = self.call(name)
        self.child(name, "accepted", "item/started")
        self.fail(call)

    def tick(self, seconds):
        self.now += seconds
        self.turn._stall_check()

    def test_a_spawn_admitted_and_never_started_is_no_pip_past_the_threshold(self):
        # Its item started with no spawn call open, so nothing ties it to a failure: the stall timer finds it.
        self.child("a", "accepted", "item/started")
        self.child("a", "running")
        self.child("b", "accepted", "item/started")
        self.assertEqual(self.out[-1]["count"], 2)
        self.tick(899)
        self.assertEqual(self.out[-1]["count"], 2)
        self.tick(1)
        self.assertEqual(self.out[-1], {"kind": "child-agents", "count": 1, "labels": ["main/a/1"]})
        self.assertEqual(sorted(self.agents.running), ["item-a", "item-b"])     # never ended: only shown
        self.assertEqual(self.agents.stalled, {"item-b"})
        self.assertEqual(self.turn.children, 2)
        self.assertEqual(self.agents.labels(), ["main/a/1", "main/b/1"])    # the live first

    def test_a_failed_spawn_ends_its_item_at_once(self):
        self.child("a", "running", "item/started")
        self.spawn_failed("b")
        self.assertEqual(self.out[-1], {"kind": "child-agents", "count": 1, "labels": ["main/a/1"]})
        self.assertEqual(sorted(self.agents.running), ["item-a", "item-b"])     # still tracked: only shown
        self.assertEqual(self.agents.stalled, {"item-b"})
        self.assertIsNone(self.agents.next_stall_at())
        self.assertEqual(self.agents.spawns, {})

    def test_a_failed_spawns_item_comes_back_only_when_its_status_changes(self):
        self.spawn_failed("b")
        self.assertEqual(self.shown(), (0, {"item-b"}))
        # Muse sends an item again unchanged (fixtures/muse-1.4.25-subagent-wait.json, messages 10 and 11): no step.
        self.child("b", "accepted")
        self.child("b", "accepted", "item/started")
        self.assertEqual(self.shown(), (0, {"item-b"}))
        self.assertIsNone(self.agents.next_stall_at())
        self.child("b", "starting")                 # its status changed: live again, and timed from now
        self.assertEqual(self.shown(), (1, set()))
        self.tick(899)
        self.assertEqual(self.out[-1]["count"], 1)
        self.tick(1)
        self.assertEqual(self.shown(), (0, {"item-b"}))
        self.child("b", "starting")                 # unchanged again
        self.assertEqual(self.shown(), (0, {"item-b"}))
        self.child("b", "running")
        self.assertEqual(self.shown(), (1, set()))

    def test_an_unchanged_update_does_not_restart_the_wait(self):
        # Measured from when its status last changed, not from when Muse last sent its item.
        self.child("a", "accepted", "item/started")
        self.tick(600)
        self.child("a", "accepted")
        self.assertEqual(self.agents.next_stall_at(), 1900.0)
        self.tick(299)
        self.assertEqual(self.shown(), (1, set()))
        self.tick(1)
        self.assertEqual(self.shown(), (0, {"item-a"}))

    def test_an_item_with_no_control_status_never_waits_or_stalls(self):
        # Counted by its status alone (a reminder agent's item, or a sub-agent's that gives none): it is not waiting
        # to start, so neither the timer nor a failed call stalls it, and sending it again changes nothing.
        call = self.call("a")
        self.child("a", None, "item/started")
        self.assertEqual((self.shown(), self.agents.waiting), ((1, set()), {}))
        self.fail(call)
        self.child("a", None)
        self.tick(3600)
        self.assertEqual((self.shown(), self.agents.waiting), ((1, set()), {}))
        self.child("a", "accepted")                 # it gives one now: a change, and it waits from here
        self.assertEqual(self.agents.next_stall_at(), self.now + 900)
        self.child("a", None)                       # and none again: a change back
        self.assertEqual(self.agents.waiting, {})

    def test_a_kind_or_status_that_is_no_text_raises_nothing(self):
        for item in ({"itemId": "i1", "kind": ["subagent"], "status": "inProgress", "controlStatus": "running"},
                     {"itemId": "i2", "kind": {"is": "subagent"}, "status": "inProgress"},
                     {"itemId": "i3", "kind": "subagent", "status": "inProgress", "controlStatus": ["running"]},
                     {"itemId": "i4", "kind": "subagent", "status": "inProgress", "controlStatus": {"at": "accepted"}},
                     {"itemId": ["i5"], "kind": "subagent", "status": "inProgress", "controlStatus": "running"}):
            for method in ("item/started", "item/updated", "item/completed"):
                self.assertEqual(self.agents.update(method, {"sessionId": "s", "item": item}), 0, item)
        # A status that is no text is none this driver knows: it ends an item that was counted.
        self.child("a", "running", "item/started")
        self.child("a", ["running"])
        self.assertEqual((self.agents.running, self.agents.status), ({}, {}))

    def test_two_items_of_the_same_task_name_in_the_window_end_neither(self):
        first, second = self.call("b1", task="b"), self.call("b2", task="b")
        self.child("b1", "accepted", "item/started", path="main/b/1")
        self.child("b2", "accepted", "item/started", path="main/b/2")
        self.fail(first)
        self.fail(second)
        self.assertEqual(self.out[-1]["count"], 2)
        self.assertEqual(self.agents.stalled, set())
        self.tick(900)                              # the stall timer still finds them
        self.assertEqual(self.out[-1]["count"], 0)

    def test_a_failed_call_with_no_item_beside_a_same_name_sibling_ends_nothing(self):
        # One batch spawns two "worker"s: A is refused and makes no item, B is admitted and its item starts in A's
        # window. A's failure must not end B's healthy child: two open calls of one task_name tie neither.
        refused, admitted = self.call("A", task="worker"), self.call("B", task="worker")
        self.child("B", "accepted", "item/started", path="main/worker/1")
        self.fail(refused)
        self.assertEqual((self.out[-1]["count"], self.agents.stalled), (1, set()))
        self.fail(admitted)                         # its sibling is still tied after the first completed
        self.assertEqual((self.out[-1]["count"], self.agents.stalled), (1, set()))
        self.assertEqual((self.agents.spawns, self.agents.tied), ({}, set()))

    def test_three_calls_of_one_task_name_open_at_once_end_nothing(self):
        calls = [self.call(name, task="worker") for name in ("A", "B", "C")]
        self.assertEqual(self.agents.tied, {"call-A", "call-B", "call-C"})
        self.child("B", "accepted", "item/started", path="main/worker/1")
        for call in calls:
            self.fail(call)
            self.assertEqual(self.shown(), (1, set()))
        self.assertEqual((self.agents.spawns, self.agents.tied, self.agents.named), ({}, set(), {"worker"}))
        self.tick(900)                              # the stall timer stands for a tied call's child
        self.assertEqual(self.shown(), (0, {"item-B"}))

    def test_a_third_call_after_a_tied_pair_ended_is_tied_too(self):
        # The pair's answers are in, and one of them may yet report its child's item late: a third call of the name,
        # open alone, could take that item for its own.
        first, second = self.call("A", task="worker"), self.call("B", task="worker")
        self.fail(first)
        self.succeed(second, "B")
        third = self.call("C", task="worker")
        self.assertEqual(self.agents.tied, {"call-C"})
        self.child("B", "accepted", "item/started", path="main/worker/1")    # the second call's, late
        self.fail(third)
        self.assertEqual(self.shown(), (1, set()))

    def test_a_childs_item_that_starts_late_inside_a_later_call_of_its_name_is_not_ended(self):
        # Call A succeeds before its child's item is reported; call B, of the same task name, then starts, A's item
        # starts in B's window, and B fails having made none. B's failure must not end A's healthy child
        # (models/RpcChildAgents.tla OwnChildOnly; WRpcSpawnForgot is the driver that did).
        first = self.call("A", task="worker")
        self.succeed(first, "A")
        second = self.call("B", task="worker")
        self.child("A", "accepted", "item/started", path="main/worker/1")
        self.fail(second)
        self.assertEqual(self.shown(), (1, set()))
        self.child("A", "running")
        self.assertEqual(self.shown(), (1, set()))

    def test_the_turns_end_forgets_its_task_names(self):
        # A call of the next turn is not tied by one of the last: alone with the item it made, its failure ends it.
        first = self.call("A", task="worker")
        self.child("A", "running", "item/started", path="main/worker/1")
        self.succeed(first, "A")
        self.turn_ends()
        self.assertEqual((self.agents.spawns, self.agents.tied, self.agents.named), ({}, set(), set()))
        second = self.call("B", task="worker")
        self.assertEqual(self.agents.tied, set())
        self.child("B", "accepted", "item/started", path="main/worker/2")
        self.fail(second)
        self.assertEqual(self.shown(), (1, {"item-B"}))

    def test_a_childs_item_started_twice_is_one_item_and_joins_no_later_call(self):
        # Sent again inside the call that made it: still the one item of the window.
        call = self.call("a")
        self.child("a", "accepted", "item/started")
        self.child("a", "accepted", "item/started")
        self.assertEqual(self.agents.spawns, {"call-a": ("a", [("item-a", "main/a/1")])})
        self.fail(call)
        self.assertEqual(self.shown(), (0, {"item-a"}))
        # Sent again in a later turn, inside a call of the same name that made no item: an item the tracker already
        # counts starts in no window, so that call's failure does not end it.
        call = self.call("b")
        self.child("b", "accepted", "item/started")
        self.succeed(call, "b")
        self.turn_ends()
        later = self.call("b2", task="b")
        self.child("b", "accepted", "item/started")
        self.assertEqual(self.agents.spawns, {"call-b2": ("b", [])})
        self.fail(later)
        self.assertEqual(self.shown(), (1, {"item-a"}))

    def test_a_calls_item_started_twice_keeps_its_window_and_ties_nothing(self):
        call = self.call("a")
        self.child("a", "accepted", "item/started")
        self.turn.child_agents(self.agents.update("item/started", {"sessionId": "s", "item": call}))
        self.assertEqual((self.agents.spawns, self.agents.tied),
                         ({"call-a": ("a", [("item-a", "main/a/1")])}, set()))
        self.fail(call)
        self.assertEqual(self.shown(), (0, {"item-a"}))

    def test_a_task_name_with_a_slash_ends_nothing(self):
        # "f/1/g" could name a grandchild's path (main/f/1/g/1), so it ties no item.
        call = self.call("x", task="f/1/g")
        self.child("g", "accepted", "item/started", path="main/f/1/g/1")
        self.fail(call)
        self.assertEqual((self.out[-1]["count"], self.agents.stalled), (1, set()))

    def test_open_calls_hold_only_their_own_items_and_drop_at_turn_end(self):
        call = self.call("a")
        self.call("b")
        self.child("c", "accepted", "item/started")
        self.child("a", "accepted", "item/started")
        self.assertEqual(self.agents.spawns, {"call-a": ("a", [("item-a", "main/a/1")]), "call-b": ("b", [])})
        self.agents.update("turn/completed", {"sessionId": "s", "turnId": "t1"})    # their completions never came
        self.assertEqual((self.agents.spawns, self.agents.tied, self.agents.named), ({}, set(), set()))
        self.fail(call)                             # a completion after the turn's end ends nothing
        self.assertEqual(self.agents.stalled, set())

    def test_absurdly_nested_args_raise_nothing(self):
        call = {"itemId": "call-deep", "kind": "toolCall", "tool": "subagent_spawn", "status": "inProgress",
                "args": "[" * 100 + "]" * 100}
        # How deep the parser goes before it raises RecursionError is the build's: the parse is made to raise it.
        with patch.object(backends.json, "loads", side_effect=RecursionError):
            self.agents.update("item/started", {"sessionId": "s", "item": call})
        self.assertEqual(self.agents.spawns, {"call-deep": (None, [])})

    def test_only_a_failed_call_ends_and_only_the_item_it_plainly_made(self):
        # A spawn that succeeds ends nothing, though its item is still accepted when the call completes.
        call = self.call("a")
        self.child("a", "accepted", "item/started")
        self.turn.child_agents(self.agents.update("item/completed", {"sessionId": "s", "item": {
            **call, "status": "completed", "visibleOutput": '{"status":"accepted","subagent_id":"subagent-a"}'}}))
        self.assertEqual((self.out[-1]["count"], self.agents.stalled), (1, set()))
        # An item of another task_name in the window, or one that started before the call, is not its.
        self.child("c", "accepted", "item/started")
        call = self.call("b")
        self.child("d", "accepted", "item/started")
        self.fail(call)
        self.assertEqual((self.out[-1]["count"], self.agents.stalled), (3, set()))
        # One already running when the call fails is no spawn that never started.
        call = self.call("e")
        self.child("e", "accepted", "item/started")
        self.child("e", "running")
        self.fail(call)
        self.assertEqual((self.out[-1]["count"], self.agents.stalled), (4, set()))
        # A child's own child (main/f/1/g/1) is not main/<task_name>/<n>.
        call = self.call("f")
        self.child("g", "accepted", "item/started", path="main/f/1/g/1")
        self.fail(call)
        self.assertEqual((self.out[-1]["count"], self.agents.stalled), (5, set()))

    def test_a_running_child_never_stalls(self):
        # Muse sends no update while a child works: quiet is no sign.
        self.child("a", "running", "item/started")
        self.tick(3600 * 5)
        self.assertEqual(self.out[-1]["count"], 1)
        self.assertIsNone(self.agents.next_stall_at())

    def test_an_update_is_a_step_and_a_start_ends_the_wait(self):
        self.child("a", "accepted", "item/started")
        self.tick(600)
        self.child("a", "starting")                 # updated: measured from now
        self.tick(600)
        self.assertEqual(self.out[-1]["count"], 1)
        self.tick(300)
        self.assertEqual(self.out[-1]["count"], 0)
        self.child("a", "running")                  # it started after all: live again, and never stalls now
        self.assertEqual(self.out[-1]["count"], 1)
        self.assertEqual(self.agents.stalled, set())
        self.tick(3600)
        self.assertEqual(self.out[-1]["count"], 1)

    def test_a_stalled_child_that_ends_leaves_nothing(self):
        self.spawn_failed("b")
        self.tick(900)
        self.child("b", "closed")
        self.assertEqual((self.agents.running, self.agents.stalled, self.agents.waiting, self.agents.status),
                         ({}, set(), {}, {}))
        self.assertEqual(self.out[-1]["count"], 0)

    def test_the_recorded_spawn_starts_long_before_the_threshold(self):
        # fixtures/muse-1.4.25-subagent-wait.json: accepted, then running 135 ms later; nothing stalls.
        recorded = json.loads((HERE / "fixtures" / "muse-1.4.25-subagent-wait.json").read_text())
        for method, params, *_ in recorded["messages"]:
            if params.get("sessionId") == recorded["session"]:
                self.turn.child_agents(self.agents.update(method, params))
                self.tick(1)
        self.assertEqual(self.agents.stalled, set())


class MuseTurnOddMessages(unittest.TestCase):
    """backends.muse_turn reads whatever Muse sends: a notification that lacks the field a line of the loop reads (an
    item, its text, a turn id, the turn's terminal), or carries one of another type, raises nothing but the turn's own
    failure. Scripted messages, each await answered inline: no timer, no event loop, no harness."""

    def run_turn(self, *events):
        from types import SimpleNamespace
        from unittest.mock import AsyncMock, Mock
        turn = SimpleNamespace(sid="s", agents=backends.MuseAgents(stall_seconds=900, clock=lambda: 0.0),
                               slots=backends.SpawnSlots(8), child_agents=Mock(), steered_end=AsyncMock(), block=Mock())
        rpc = SimpleNamespace(event=AsyncMock(side_effect=list(events)), call=AsyncMock(return_value={}))
        return turn, backends.muse_turn(rpc, turn, "t", steer=False)

    ODD = (
        ("item/completed", {"sessionId": "s"}),
        ("item/completed", {"sessionId": "s", "item": "no item"}),
        ("item/completed", {"sessionId": "s", "item": {"turnId": "t", "kind": "agentMessage"}}),
        ("item/completed", {"sessionId": "s", "item": {"turnId": "t", "kind": "agentMessage", "text": ["no text"]}}),
        ("item/started", {"sessionId": "s", "item": {"itemId": "i", "kind": ["subagent"], "controlStatus": {"a": 1}}}),
        ("item/updated", {"sessionId": "s", "item": {"itemId": "i", "kind": "subagent", "controlStatus": ["running"]}}),
        ("turn/completed", {"sessionId": "s"}),
        ("turn/completed", {"sessionId": "s", "turnId": ["t"], "terminal": "completed"}),
    )

    def test_a_turn_that_completes_after_them_ends_well(self):
        turn, running = self.run_turn(
            *self.ODD,
            ("item/completed", {"sessionId": "s", "item": {"turnId": "t", "kind": "agentMessage", "text": "Done."}}),
            ("turn/completed", {"sessionId": "s", "turnId": "t", "terminal": "completed"}))
        with self.assertRaises(StopIteration):
            running.send(None)
        turn.block.assert_called_once_with("Done.")
        self.assertEqual(turn.agents.running, {})

    def test_a_turn_completed_with_no_terminal_is_the_turns_failure(self):
        turn, running = self.run_turn(*self.ODD, ("turn/completed", {"sessionId": "s", "turnId": "t"}))
        with self.assertRaises(backends.Failure) as failed:
            running.send(None)
        self.assertEqual(str(failed.exception), "Muse did not complete the turn.")
        turn.block.assert_not_called()


class RecordedAntigravityAgents(unittest.TestCase):
    """backends.AntigravityAgents over Antigravity 1.5.16's own messages (fixtures/antigravity-1.5.16-subagent-*.json),
    recorded from agy acp with the nexus-project profile and a nexus-worker agent against a scripted Gemini gateway."""

    def changes(self, name):
        recorded = json.loads((HERE / "fixtures" / f"antigravity-1.5.16-subagent-{name}.json").read_text())
        agents = backends.AntigravityAgents(recorded["session"])
        seen = [0]
        for method, params, *_ in recorded["messages"]:
            n = agents.update(method, params)
            if n != seen[-1]:
                seen.append(n)
        return seen[1:]

    def test_a_worker_counts_until_the_prompt_ends(self):
        self.assertEqual(self.changes("spawn"), [1])

    def test_a_refused_type_counts_nothing(self):
        self.assertEqual(self.changes("refused"), [])

    def test_each_worker_labelled_by_its_role_never_its_prompt(self):
        recorded = json.loads((HERE / "fixtures" / "antigravity-1.5.16-subagent-spawn.json").read_text())
        agents = backends.AntigravityAgents(recorded["session"])
        for method, params, *_ in recorded["messages"]:
            agents.update(method, params)
        self.assertEqual(agents.labels(), ["Hostname Runner"])


class AccountFiles(unittest.TestCase):
    def test_unsafe_path_and_marker(self):
        with tempfile.TemporaryDirectory() as root, patch.dict(os.environ, HOME=root):
            home = account_runtime.home_for("codex", "first", create=True)
            parent = home.parent
            home.rmdir()
            home.symlink_to(parent, target_is_directory=True)
            with self.assertRaises(OSError):
                account_runtime.home_for("codex", "first")
            home.unlink()
            home.mkdir(mode=0o700)
            marker = home / account_runtime.RECEIPT
            for mode, contents in ((0o644, b"codex\n"), (0o600, b"grok\n"), (0o600, b"codex\njunk")):
                marker.write_bytes(contents)
                marker.chmod(mode)
                with self.assertRaises(ValueError):
                    account_runtime.enrolled(home, "codex")
            marker.unlink()
            marker.symlink_to("/dev/null")
            with self.assertRaises(OSError):
                account_runtime.enrolled(home, "codex")

    def test_case_aliases_never_share_a_login(self):
        with tempfile.TemporaryDirectory() as root, patch.dict(os.environ, HOME=root):
            home = account_runtime.home_for("grok", "_example", create=True)
            account_runtime.store_receipt(home, "grok")
            if (home.parent / "_Example").exists():
                with self.assertRaises(ValueError):
                    account_runtime.home_for("grok", "_Example", create=True)
            else:
                second = account_runtime.home_for("grok", "_Example", create=True)
                self.assertIsNone(account_runtime.enrolled(second, "grok"))
            self.assertTrue(account_runtime.enrolled(home, "grok"))

    def test_case_aliases_of_provider_and_receipt_are_refused(self):
        with tempfile.TemporaryDirectory() as root, patch.dict(os.environ, HOME=root):
            home = account_runtime.home_for("grok", "first", create=True)
            account_runtime.store_receipt(home, "grok")
            uppercase = home / ".NEXUS-ENROLLED"
            if not uppercase.exists():
                self.skipTest("filesystem distinguishes case")
            marker = home / account_runtime.RECEIPT
            marker.rename(uppercase)
            with self.assertRaises(ValueError):
                account_runtime.enrolled(home, "grok")
            home.parent.rename(home.parent.with_name("Grok"))
            with self.assertRaises(ValueError):
                account_runtime.home_for("grok", "first")

    def test_receipt_commit_cannot_revive_revoked_pending_enrollment(self):
        with tempfile.TemporaryDirectory() as root, patch.dict(os.environ, HOME=root):
            home = account_runtime.home_for("muse", "work", create=True)
            ticket = home / account_runtime.PENDING
            ticket.write_bytes(b"one")
            ticket.chmod(0o600)
            with self.assertRaises(ValueError):
                account_runtime.store_receipt(home, "muse", pending=b"other")
            self.assertIsNone(account_runtime.enrolled(home, "muse"))
            account_runtime.store_receipt(home, "muse", pending=b"one")
            self.assertFalse(ticket.exists())
            account_runtime.store_receipt(home, "muse", pending=b"one")
            observed = account_runtime.enrolled(home, "muse")
            self.assertTrue(account_runtime.remove_receipt_if_current(home, "muse", observed))
            with self.assertRaises(ValueError):
                account_runtime.store_receipt(home, "muse", pending=b"one")
            self.assertIsNone(account_runtime.enrolled(home, "muse"))

    def test_concurrent_reenrollment_survives_refusal(self):
        with tempfile.TemporaryDirectory() as root, patch.dict(os.environ, HOME=root):
            home = account_runtime.home_for("grok", "example", create=True)
            account_runtime.store_receipt(home, "grok")
            first = account_runtime.enrolled(home, "grok")
            account_runtime.store_receipt(home, "grok")
            second = account_runtime.enrolled(home, "grok")
            pending = home / account_runtime.PENDING
            pending.touch(mode=0o600)
            self.assertFalse(account_runtime.remove_receipt_if_current(home, "grok", first))
            self.assertTrue(pending.exists())
            self.assertTrue(account_runtime.remove_receipt_if_current(home, "grok", second))
            self.assertFalse(pending.exists())
            self.assertIsNone(account_runtime.enrolled(home, "grok"))


class SessionMeterDriverTests(unittest.TestCase):
    """Real-fixture playback and unit coverage for nexus_health's live SessionMeter across Codex, Grok, Antigravity,
    and Muse (roadmap t-fh-status-meter)."""

    def _turn(self, harness, sid="sess-1", args=None):
        if args is None:
            args = SimpleNamespace(model="", effort="", cwd=".", bus_status=False, native_bus=False, bus_sender=None)
        turn = driver.Turn(args, "hi", 1)
        turn.harness = harness
        turn.sid = sid
        turn.agents = None
        turn.slots = None
        return turn, args

    def test_codex_fixture_updates_context_window_total_tokens_and_ignores_subagents(self):
        recorded = json.loads((HERE / "fixtures" / "codex-0.167.2-steer-late.json").read_text())
        root_sid = recorded["session"]
        turn, args = self._turn("codex", sid=root_sid)
        for method, params in recorded["messages"]:
            if method == "thread/tokenUsage/updated" and params.get("threadId") == root_sid:
                backends.codex_usage(turn, params.get("tokenUsage"))
            elif method == "account/rateLimits/updated":
                backends.codex_quota(turn, params.get("rateLimits"))
        # Ignored child thread must not overwrite root context or totals.
        backends.codex_usage(turn, None)
        snap = turn.current_meter().snapshot()
        self.assertEqual(snap["context_window"], 258400)
        self.assertGreater(snap["context_used"], 0)
        self.assertNotIn("cost_usd", snap)
        # Continuing on the next Turn with the same `args` preserves cumulative meter while resetting turn `done.usage`.
        turn2, _ = self._turn("codex", sid=root_sid, args=args)
        self.assertEqual(turn2.usage, {})
        self.assertEqual(turn2.current_meter().snapshot()["context_window"], 258400)
        line = asyncio.run(turn2.health())["content"][0]["text"].splitlines()[-1]
        self.assertIn("context ", line)
        self.assertIn("/258.4k ", line)
        self.assertNotIn("cost ", line)

    def test_grok_fixture_tracks_live_uncached_tokens_ignores_subagents_and_zero_total_and_replaces_cleanly(self):
        recorded = json.loads((HERE / "fixtures" / "grok-1.0.92-goal-pause.json").read_text())
        root_sid = recorded["session"]
        turn, _ = self._turn("grok", sid=root_sid)
        update = backends.acp_update(turn)
        for method, params in recorded["messages"]:
            if method == "session/update" and params.get("sessionId") == root_sid and params.get("update", {}).get("sessionUpdate") == "agent_message_chunk":
                continue
            update(method, params)
        # Child subagent messages ran during the fixture; verify only root events populated model window and non-zero context.
        snap_mid = turn.current_meter().snapshot()
        self.assertEqual(snap_mid["context_window"], 256000)
        self.assertEqual(snap_mid["context_used"], 36408)
        # Now isolate a synthetic 2-call turn where response_completed.usage.input_tokens is already uncached, followed by
        # _meta.usage inclusive of cachedReadTokens -> commit_live_tokens replaces turn_live cleanly without doubling!
        turn_iso, _ = self._turn("grok", sid="s-grok")
        up = backends.acp_update(turn_iso)
        up("_x.ai/models/update", {"availableModels": [{"modelId": "grok-4.7", "_meta": {"totalContextTokens": 256000}}],
                                   "currentModelId": "grok-4.7"})
        up("session/update", {"sessionId": "s-grok", "_meta": {"totalTokens": 17943}, "update": {"sessionUpdate": "thought"}})
        up("session/update", {"sessionId": "child-9", "_meta": {"totalTokens": 999999}, "update": {"sessionUpdate": "thought"}})
        up("_x.ai/session_notification", {"sessionId": "s-grok", "update": {
            "sessionUpdate": "response_completed",
            "usage": {"input_tokens": 631, "cache_read_input_tokens": 34944, "cache_creation_input_tokens": 0, "output_tokens": 15}}})
        up("_x.ai/session_notification", {"sessionId": "child-9", "update": {
            "sessionUpdate": "response_completed",
            "usage": {"input_tokens": 88888, "cache_read_input_tokens": 0, "cache_creation_input_tokens": 0, "output_tokens": 99}}})
        mid = turn_iso.current_meter().snapshot()
        self.assertEqual(mid["context_used"], 17943)
        self.assertEqual(mid["context_window"], 256000)
        self.assertEqual(mid["tokens"], {"input": 631, "output": 15, "cached_read": 34944, "cached_write": 0})
        # Session/prompt finishes with _meta.usage inclusive of cachedReadTokens (631 + 34944 = 35575) and _meta.totalTokens: 0.
        backends.acp_usage(turn_iso, {"inputTokens": 35575, "outputTokens": 15, "cachedReadTokens": 34944, "cacheCreationTokens": 0},
                           replace_live=True)
        fin = turn_iso.current_meter().snapshot()
        self.assertEqual(fin["context_used"], 17943)
        self.assertEqual(fin["tokens"], {"input": 631, "output": 15, "cached_read": 34944, "cached_write": 0})
        self.assertEqual(turn_iso.usage, {"input_tokens": 631, "output_tokens": 15, "cache_read_tokens": 34944, "cache_write_tokens": 0})

    def test_antigravity_and_muse_fixtures_and_missing_session_reset(self):
        ag = json.loads((HERE / "fixtures" / "antigravity-1.5.16-subagent-cancel.json").read_text())
        turn_ag, _ = self._turn("antigravity", sid=ag["session"])
        up_ag = backends.acp_update(turn_ag)
        for method, params in ag["messages"]:
            if method == "session/update" and params.get("update", {}).get("sessionUpdate") == "usage_update":
                up_ag(method, params)
        self.assertEqual(turn_ag.current_meter().snapshot(), {"context_used": 15, "context_window": 1000000})

        ms = json.loads((HERE / "fixtures" / "muse-1.4.25-steer-late.json").read_text())
        turn_ms, _ = self._turn("muse", sid=ms["session"])
        for method, params in ms["messages"]:
            if method == "session/tokenUsage" and params.get("sessionId") == ms["session"]:
                backends.muse_usage(turn_ms, params)
        turn_ms.quota(300, 12)
        snap_ms = turn_ms.current_meter().snapshot()
        self.assertNotIn("context_window", snap_ms)
        self.assertGreater(snap_ms["context_used"], 0)
        # Missing session resets conversation metrics while keeping quota!
        with patch.object(driver, "error"):
            turn_ms.missing()
        after_missing = turn_ms.current_meter().snapshot()
        self.assertEqual(list(after_missing.keys()), ["quota"])
        self.assertEqual(after_missing["quota"], [{"minutes": 300, "used_percent": 12}])

    def test_acp_step_boundaries_emit_text_end_for_grok_and_antigravity_without_splitting_subagent_tools(self):
        emitted = []
        with patch.object(driver, "emit", side_effect=lambda kind, **fields: emitted.append({"kind": kind, **fields})):
            # Grok: step 1 ends with response_completed + nexus_bus_send tool_call; step 2 starts without leading space.
            turn_g, _ = self._turn("grok", sid="s-grok-steps")
            up_g = backends.acp_update(turn_g)
            up_g("session/update", {"sessionId": "s-grok-steps", "update": {
                "sessionUpdate": "agent_message_chunk",
                "content": {"type": "text", "text": "Hold until that guidance is in."}}})
            up_g("_x.ai/session_notification", {"sessionId": "s-grok-steps", "update": {"sessionUpdate": "response_completed"}})
            up_g("session/update", {"sessionId": "s-grok-steps", "update": {
                "sessionUpdate": "tool_call", "toolCallId": "tc-bus", "name": "nexus_bus_send", "status": "completed"}})
            up_g("session/update", {"sessionId": "s-grok-steps", "update": {
                "sessionUpdate": "agent_message_chunk",
                "content": {"type": "text", "text": "Ada has the guidance question in her current turn."}}})
            up_g("_x.ai/session_notification", {"sessionId": "s-grok-steps", "update": {"sessionUpdate": "response_completed"}})
            grok_text = [(e["kind"], e.get("delta")) for e in emitted if e["kind"] in ("text", "text-end")]
            self.assertEqual(grok_text, [
                ("text", "Hold until that guidance is in."),
                ("text-end", None),
                ("text", "Ada has the guidance question in her current turn."),
                ("text-end", None),
            ])

            # Antigravity: subagent tool_call ("sub-1:call-1") must NOT split mid-sentence parent streaming, whereas
            # parent tool_call / agent_thought_chunk DOES emit text-end and re-arms quota_notice buffering on step 2.
            emitted.clear()
            turn_a, _ = self._turn("antigravity", sid="s-agy-steps")
            up_a = backends.acp_update(turn_a)
            up_a("session/update", {"sessionId": "s-agy-steps", "update": {
                "sessionUpdate": "agent_message_chunk",
                "content": {"type": "text", "text": "Keep going on the "}}})
            up_a("session/update", {"sessionId": "s-agy-steps", "update": {
                "sessionUpdate": "tool_call", "toolCallId": "sub-1:call-1", "name": "call_mcp_tool", "status": "in_progress"}})
            up_a("session/update", {"sessionId": "s-agy-steps", "update": {
                "sessionUpdate": "agent_message_chunk",
                "content": {"type": "text", "text": "read."}}})
            up_a("session/update", {"sessionId": "s-agy-steps", "update": {
                "sessionUpdate": "tool_call", "toolCallId": "parent-call-1", "name": "nexus_bus_send", "status": "completed"}})
            up_a("session/update", {"sessionId": "s-agy-steps", "update": {
                "sessionUpdate": "agent_message_chunk",
                "content": {"type": "text", "text": "Waiting on a child stays blue."}}})
            up_a("session/update", {"sessionId": "s-agy-steps", "update": {"sessionUpdate": "agent_thought_chunk"}})
            agy_text = [(e["kind"], e.get("delta")) for e in emitted if e["kind"] in ("text", "text-end")]
            self.assertEqual(agy_text, [
                ("text", "Keep going on the "),
                ("text", "read."),
                ("text-end", None),
                ("text", "Waiting on a child stays blue."),
                ("text-end", None),
            ])

            # Step 2 split-chunk quota notice after step 1 text-end raises usage-limit without leaking partial text.
            emitted.clear()
            with self.assertRaises(backends.Failure) as ctx:
                up_a("session/update", {"sessionId": "s-agy-steps", "update": {
                    "sessionUpdate": "agent_message_chunk",
                    "content": {"type": "text", "text": "⚠ Individual quota "}}})
                up_a("session/update", {"sessionId": "s-agy-steps", "update": {
                    "sessionUpdate": "agent_message_chunk",
                    "content": {"type": "text", "text": "reached. Please upgrade your subscription to increase your limits. Resets in 15m."}}})
                up_a.release()
            self.assertEqual(ctx.exception.code, "usage-limit")
            self.assertEqual([e for e in emitted if e["kind"] == "text"], [])


class StopCrossingTheEnd(unittest.IsolatedAsyncioTestCase):
    """A stop that crosses a turn's end is ignored (docs/driver-protocol.md rule 7): once the turn's outcome is decided
    its wrap-up (the failure handler, then the finally's reap and resources) runs whole, and the driver keeps going.
    No harness is started: the turn fails at once (no sign-in), and each window is held open by an event."""

    async def run_window(self, window, interrupt):
        entered, gate, closed = asyncio.Event(), asyncio.Event(), []

        async def held():
            entered.set()
            await gate.wait()

        async def refusal_cut(harness, exc, rpc, home):
            if window == "failure":
                await held()
            return None

        class Stack(contextlib.AsyncExitStack):
            async def aclose(self):
                if window == "finally":
                    await held()
                await super().aclose()
                closed.append(True)

        reader = asyncio.StreamReader()
        with tempfile.TemporaryDirectory() as home:
            args = SimpleNamespace(harness="grok", account="test", account_home=Path(home), cwd=home, resume=None,
                                   limit=None, project_root=None, keep_out=[], instructions="")
            out = io.StringIO()
            with contextlib.redirect_stdout(out), patch.object(driver, "enrolled", lambda *a: None), \
                    patch.object(driver, "home_for", lambda *a: Path(home)), \
                    patch.object(driver.reach, "refusal_cut", refusal_cut), \
                    patch.object(driver, "AsyncExitStack", Stack):
                serving = asyncio.ensure_future(driver.serve(args, reader))
                reader.feed_data(b'{"kind":"send","turn":1,"prompt":"hi"}\n')
                for _ in range(200):
                    if entered.is_set():
                        break
                    await asyncio.sleep(0)
                self.assertTrue(entered.is_set(), f"the turn never reached its {window} window")
                if interrupt == "stop":
                    reader.feed_data(b'{"kind":"stop","turn":1}\n')
                else:
                    reader.feed_eof()
                for _ in range(20):
                    await asyncio.sleep(0)
                gate.set()
                for _ in range(20):
                    await asyncio.sleep(0)
                if interrupt == "stop":
                    reader.feed_eof()
                code = await serving
        return code, closed, [json.loads(line) for line in out.getvalue().splitlines()]

    async def test_a_stop_in_the_failure_handler_is_ignored(self):
        code, closed, lines = await self.run_window("failure", "stop")
        self.assertEqual(code, 1)   # the turn's no-credential ends the driver, as it does with no stop: no traceback
        self.assertEqual(closed, [True])
        kinds = [(line["kind"], line.get("code") or line.get("outcome")) for line in lines
                 if line["kind"] in ("error", "done")]
        self.assertEqual(kinds, [("error", "no-credential"), ("done", "error")])

    async def test_a_stop_in_the_wrap_up_is_ignored(self):
        code, closed, lines = await self.run_window("finally", "stop")
        self.assertEqual(code, 1)
        self.assertEqual(closed, [True])
        self.assertEqual([line.get("outcome") for line in lines if line["kind"] == "done"], ["error"])

    async def test_the_driver_ending_in_the_wrap_up_lets_it_finish(self):
        code, closed, _ = await self.run_window("finally", "eof")
        self.assertEqual(code, 0)
        self.assertEqual(closed, [True])


class TurnKeepsItsMethods(unittest.TestCase):
    """A Grok driver's second turn: args.grok_batch holds the runner the first turn made, and Turn copies args, so the
    copy must not shadow Turn.grok_batch (2026-12-15: every second turn ended "'GrokBatchRunner' object is not
    callable", reported as an invalid or late RPC response, and the driver was restarted)."""

    def test_second_turn_still_calls_grok_batch(self):
        args = SimpleNamespace(harness="grok", model="", effort="", cwd=".", bus_status=False, native_bus=False,
                               bus_sender=None)
        first = driver.Turn(args, "one", 1)
        runner = first.grok_batch()
        self.assertIs(args.grok_batch, runner)
        second = driver.Turn(args, "two", 2)
        self.assertTrue(callable(second.grok_batch))
        self.assertIs(second.grok_batch(), runner)
        self.assertEqual(second.harness, "grok")



class DriverFailureSaid(unittest.IsolatedAsyncioTestCase):
    """A turn the driver's own code fails is said as what it is: the exception's type and message and where it was
    raised, never "The harness failed to start or returned an invalid or late RPC response" (2026-12-14: "'GrokBatchRunner'
    object is not callable", from the driver, was told as the harness's). The driver goes on to its next turn. No harness
    is started: the turn's start raises in-process."""

    async def turns(self, raised, count=2):
        reader = asyncio.StreamReader()
        with tempfile.TemporaryDirectory() as home:
            args = SimpleNamespace(harness="grok", account="test", account_home=Path(home), cwd=home, resume=None,
                                   limit=None, project_root=None, keep_out=[], instructions="")

            def enrolled(*a):
                raise raised

            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err), \
                    patch.object(driver, "enrolled", enrolled), patch.object(driver, "home_for", lambda *a: Path(home)):
                serving = asyncio.ensure_future(driver.serve(args, reader))
                for n in range(1, count + 1):
                    reader.feed_data(json.dumps({"kind": "send", "turn": n, "prompt": "hi"}).encode() + b"\n")
                    for _ in range(200):
                        if out.getvalue().count('"kind": "done"') + out.getvalue().count('"kind":"done"') >= n:
                            break
                        await asyncio.sleep(0)
                reader.feed_eof()
                code = await serving
        lines = [json.loads(line) for line in out.getvalue().splitlines()]
        return code, [line for line in lines if line["kind"] in ("error", "done")], err.getvalue()

    async def test_a_driver_bug_is_said_as_its_exception_and_the_driver_goes_on(self):
        for raised in (TypeError("'GrokBatchRunner' object is not callable"), KeyError("agentCapabilities"),
                       RuntimeError("an error of the driver's own")):
            with self.subTest(type(raised).__name__):
                code, lines, err = await self.turns(raised)
                self.assertEqual(code, 0)
                self.assertEqual([(line["kind"], line.get("turn")) for line in lines],
                                 [("error", 1), ("done", 1), ("error", 2), ("done", 2)])
                cause = lines[0]["cause"]
                self.assertTrue(cause.startswith(f"The driver failed the turn: {type(raised).__name__}: "), cause)
                self.assertIn(str(raised).strip("'"), cause)
                self.assertRegex(cause, r"\(at driver\.py:\d+ in run\)$")
                self.assertNotIn("invalid or late", cause)
                self.assertNotIn("nexus_rpc/", cause)
                self.assertEqual(lines[0]["code"], "harness")
                self.assertIn(cause, err)

    async def test_a_harness_late_or_not_started_is_said_as_before(self):
        for raised in (TimeoutError("late"), PermissionError(13, "Permission denied", "/opt/grok")):
            with self.subTest(type(raised).__name__):
                _, lines, _ = await self.turns(raised, count=1)
                self.assertEqual(lines[0]["cause"],
                                 "The harness failed to start or returned an invalid or late RPC response.")


class TurnTakesOnlyItsArgs(unittest.TestCase):
    """A turn copies the names driver.TURN_ARGS lists from args, and nothing else: args also keeps objects that outlive
    a turn, and a copy of all of it shadowed a turn's own (TurnKeepsItsMethods)."""

    # Every name args carries that a turn does not copy, and why.
    TURN_OWN = {
        "grok_batch": "Turn's method; args keeps the runner it makes, read as self.args.grok_batch",
        "meter": "Turn.__init__ sets its own from args.meter (made there when args has none)",
        "names": "Turn.__init__ sets its own from args.names",
    }
    ARGS_ONLY = {
        "check": "a --check run serves no turn", "check_provider": "a --check run serves no turn",
        "startup_context_fd": "read once by main", "primary_context_fd": "read once by main",
        "host_ended": "the process's, read through turn.args", "reset_asked": "the process's, through self.args",
        "grok_batch_resume": "the process's, through self.args", "job_sweeper": "the process's, through self.args",
        "sweep_broker": "the process's, through self.args", "sweep_ledger": "the process's, through self.args",
    }
    # Names a turn sets on itself after copying them, on purpose (renew, Turn.run, the backends).
    REFINED = {"cwd", "effort", "instructions", "max_subagents", "model"}

    @staticmethod
    def sources():
        package = Path(driver.__file__).parent
        return {path.name: ast.parse(path.read_text(encoding="utf-8")) for path in sorted(package.glob("*.py"))}

    @staticmethod
    def is_args(node):
        text = ast.unparse(node)
        return text == "args" or text.endswith(".args")

    def args_names(self):
        """Every name args can carry: main's parser's dests, and every args.<name> = / setattr(args, ...) in the
        package, the names a for loop hands setattr included."""
        names = set()
        for file, tree in self.sources().items():
            # The names a setattr(args, <loop variable>, ...) takes: the literal tuple its for loop walks.
            looped = {}
            for loop in ast.walk(tree):
                if isinstance(loop, ast.For) and isinstance(loop.iter, (ast.Tuple, ast.List)):
                    first = loop.target.elts[0] if isinstance(loop.target, ast.Tuple) else loop.target
                    items = [e.elts[0] if isinstance(e, ast.Tuple) and e.elts else e for e in loop.iter.elts]
                    for inner in (n for statement in loop.body for n in ast.walk(statement)):
                        looped[id(inner)] = (first, items)
            for node in ast.walk(tree):
                targets = (node.targets if isinstance(node, ast.Assign) else
                           [node.target] if isinstance(node, (ast.AugAssign, ast.AnnAssign)) else [])
                for target in targets:
                    for part in ast.walk(target):
                        if isinstance(part, ast.Attribute) and self.is_args(part.value):
                            names.add(part.attr)
                if not isinstance(node, ast.Call):
                    continue
                func = ast.unparse(node.func)
                if func == "setattr" and self.is_args(node.args[0]):
                    name = node.args[1]
                    if isinstance(name, ast.Constant):
                        names.add(name.value)
                    else:
                        variable, items = looped[id(node)]
                        self.assertEqual(ast.unparse(variable), ast.unparse(name))
                        names.update(item.value for item in items)
                elif func.endswith("add_argument") and file == "driver.py":
                    flag = [a.value for a in node.args if a.value.startswith("--")] or [node.args[0].value]
                    names.add(flag[0].lstrip("-").replace("-", "_"))
        return names

    def test_every_name_args_carries_is_copied_or_kept_off(self):
        names = self.args_names()
        self.assertIn("harness", names)
        self.assertIn("grok_batch", names)
        self.assertIn("toolkit", names)   # a setattr loop's
        kept = set(self.TURN_OWN) | set(self.ARGS_ONLY)
        self.assertFalse(driver.TURN_ARGS & kept)
        # A new name on args is listed in driver.TURN_ARGS when a turn reads it, or here with why it is not.
        self.assertEqual(names - driver.TURN_ARGS - kept, set())
        self.assertEqual(driver.TURN_ARGS - names, set())

    def test_names_kept_on_args_are_never_read_through_a_turn(self):
        """A turn read as turn.<name>, self.<name> in Turn, x.turn.<name>, getattr(<a turn>, "<name>") or the
        get("<name>") of backends.served_methods."""
        def a_turn(node, in_turn):
            text = ast.unparse(node)
            return text in ("turn", "_turn") or text.endswith((".turn", "._turn")) or (in_turn and text == "self")
        reads = []
        for file, tree in self.sources().items():
            turn_class = next((c for c in tree.body if isinstance(c, ast.ClassDef) and c.name == "Turn"), None)
            inside = {id(n) for n in ast.walk(turn_class)} if turn_class else set()
            for node in ast.walk(tree):
                if isinstance(node, ast.Attribute) and a_turn(node.value, id(node) in inside):
                    name = node.attr
                elif (isinstance(node, ast.Call) and len(node.args) >= 2 and isinstance(node.args[1], ast.Constant)
                      and ast.unparse(node.func) in ("getattr", "hasattr") and a_turn(node.args[0], id(node) in inside)):
                    name = node.args[1].value
                elif (isinstance(node, ast.Call) and ast.unparse(node.func) == "get" and len(node.args) == 1
                      and isinstance(node.args[0], ast.Constant)):
                    name = node.args[0].value
                else:
                    continue
                if name in self.ARGS_ONLY:
                    reads.append(f"{file}:{node.lineno} {name}")
        self.assertEqual(reads, [])

    def test_no_listed_name_is_one_of_turns_own(self):
        bare = driver.Turn(SimpleNamespace(), "p", 1)
        for name in driver.TURN_ARGS:
            self.assertFalse(hasattr(driver.Turn, name), name)   # a method, property or class attribute
            self.assertNotIn(name, vars(bare), name)              # one Turn.__init__ sets
        # Nor one a turn sets on itself later (Turn's methods, turn.<name> = in the package), but the ones it refines.
        later = set()
        for tree in self.sources().values():
            turn_class = next((c for c in tree.body if isinstance(c, ast.ClassDef) and c.name == "Turn"), None)
            inside = {id(n) for n in ast.walk(turn_class)} if turn_class else set()
            for node in ast.walk(tree):
                targets = (node.targets if isinstance(node, ast.Assign) else
                           [node.target] if isinstance(node, (ast.AugAssign, ast.AnnAssign)) else [])
                for target in targets:
                    for part in ast.walk(target):
                        owner = ast.unparse(part.value) if isinstance(part, ast.Attribute) else None
                        if owner == "turn" or (owner == "self" and id(part) in inside):
                            later.add(part.attr)
        self.assertEqual((driver.TURN_ARGS & later) - self.REFINED, set())
        self.assertIn("mcp_spec", later)

    def test_only_the_listed_names_land_on_a_turn(self):
        listed = {name: object() for name in driver.TURN_ARGS}
        unlisted = {"grok_batch": object(), "job_sweeper": object(), "host_ended": "exited", "reset_asked": True,
                    "mcp_spec": "x", "project_socket": "x", "room": "x", "dial_fd": 9, "anything_new": 1,
                    "check": True}
        args = SimpleNamespace(**listed, **unlisted)
        turn = driver.Turn(args, "p", 1)
        for name, value in listed.items():
            self.assertIs(getattr(turn, name), value, name)
        for name in unlisted:
            self.assertFalse(name in vars(turn), name)
        self.assertTrue(callable(turn.grok_batch))
        self.assertIs(turn.args, args)
        # A name args lacks is not made on the turn: it reads as its getattr default, as before.
        self.assertNotIn("toolkit", vars(driver.Turn(SimpleNamespace(harness="grok"), "p", 1)))


if __name__ == "__main__":
    unittest.main()
