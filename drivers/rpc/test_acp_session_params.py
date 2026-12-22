"""ACP session/new params, the parent's (backends.acp) and each Grok child worker's (grok_batch._run_grok_worker_acp),
against the McpServer shape the harness takes. On 2026-12-14 every Grok child worker was refused at session/new ("data
did not match any variant of untagged enum McpServer"): its entry was mcp_spec's command and args, without the name and
env ACP's stdio McpServer requires, while the parent's had both. The worker's tests injected an executor and never made
that call. Both paths now take one constructor (account_runtime.acp_session_params); these tests read the params each
path really sends.

McpServerContract runs each path's own code over a stand-in RPC peer (no process, no socket, no network, no clock) and
checks what it sent against ACP's McpServer schema. RealGrok sends those same params to a real `grok agent stdio` in a
throwaway home, through initialize and session/new: it needs grok, so it is in .github/python-no-runner-tests.txt."""

import asyncio
import json
import os
import shutil
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from nexus_rpc import account_runtime, backends, grok_account, grok_batch

SOCKET = "/tmp/nexus-test-project.sock"
WALL = "/opt/nexus/bin/nexus-sandbox"


def stdio_server(entry):
    """ACP's McpServerStdio (agent-client-protocol schema.json): name, command, args and env, all required; env a list
    of EnvVariable {name, value}."""
    return (isinstance(entry, dict) and set(entry) == {"name", "command", "args", "env"}
            and isinstance(entry["name"], str) and entry["name"]
            and isinstance(entry["command"], str) and entry["command"]
            and isinstance(entry["args"], list) and all(isinstance(a, str) for a in entry["args"])
            and isinstance(entry["env"], list)
            and all(isinstance(v, dict) and set(v) == {"name", "value"} for v in entry["env"]))


def remote_server(entry):
    """ACP's McpServerHttp and McpServerSse: type, name, url and headers (a list of HttpHeader {name, value})."""
    return (isinstance(entry, dict) and set(entry) == {"type", "name", "url", "headers"}
            and entry["type"] in ("http", "sse") and isinstance(entry["name"], str)
            and isinstance(entry["url"], str) and isinstance(entry["headers"], list))


def mcp_server(entry):
    """McpServer is an untagged union: an entry is one of its variants, else the harness refuses the session/new."""
    return stdio_server(entry) or remote_server(entry)


class Sent(Exception):
    """Stops a path once its session/new is sent: what it sent is all these tests read."""


async def parent_params(mcp, harness="grok"):
    """The session/new params backends.acp sends for a turn whose project tools are reached by `mcp`."""
    sent = []

    class Rpc:
        async def call(self, method, params, handle=None):
            if method == "initialize":
                return {"agentCapabilities": {"promptCapabilities": {"embeddedContext": True}},
                        "authMethods": [{"id": "cached_token"}]}
            if method == "authenticate":
                return {}
            if method == "session/new":
                sent.append(params)
                raise Sent()
            raise AssertionError(f"unexpected {method}")

    turn = SimpleNamespace(harness=harness, cwd="/tmp/nexus-test-room", project_socket=SOCKET, mcp_spec=mcp,
                           resume=None, missing=lambda: None, instructions="")
    with mock.patch.object(backends, "generation", lambda *a: ""):
        try:
            await backends.acp(Rpc(), turn)
        except Sent:
            pass
    return sent[0]


class FakeWorker:
    """A Grok worker process as grok_batch talks to it: lines in on stdin, ACP answers out on stdout."""

    def __init__(self):
        self.returncode = None
        self.pid = 0
        self.sent = []
        self.out = asyncio.Queue()
        worker = self

        class Stdin:
            def write(self, data):
                for line in data.decode().splitlines():
                    worker.take(json.loads(line))

            async def drain(self):
                pass

            def is_closing(self):
                return False

        class Stdout:
            async def readline(self):
                return await worker.out.get()

        self.stdin, self.stdout = Stdin(), Stdout()

    def answer(self, rid, result):
        self.out.put_nowait((json.dumps({"jsonrpc": "2.0", "id": rid, "result": result}) + "\n").encode())

    def take(self, msg):
        self.sent.append(msg)
        method, rid = msg.get("method"), msg.get("id")
        if method == "session/new":
            self.answer(rid, {"sessionId": "child-1"})
        elif method == "session/prompt":
            self.returncode = 0     # the prompt answered: the worker's end is its own, no signal is sent
            self.answer(rid, {"stopReason": "end_turn"})
            self.out.put_nowait(b"")
        elif rid is not None:
            self.answer(rid, {})

    async def wait(self):
        return 0


async def worker_params(mcp, dial_fd=None):
    """The session/new params, command and descriptors grok_batch's real worker path sends and starts with."""
    worker = FakeWorker()
    started = {}

    def command(binary, home, cwd, **kw):
        started["command"] = kw
        return ["grok-worker"]

    async def spawn(*argv, **kw):
        started["spawn"] = kw
        return worker

    task = grok_batch.BatchTask(id="t1", batch_id="b1", label="t1", prompt="hello")
    with (mock.patch.object(grok_account, "worker_command", command),
          mock.patch.object(grok_batch, "process_env", lambda *a: {}),
          mock.patch.object(asyncio, "create_subprocess_exec", spawn)):
        await grok_batch._run_grok_worker_acp(
            task, binary="grok", home=Path("/tmp/nexus-test-home"), cwd="/tmp/nexus-test-work",
            project_socket=SOCKET, served_tools=set(), model=None, timeout_seconds=5,
            mcp=mcp, dial_fd=dial_fd)
    new = [m["params"] for m in worker.sent if m.get("method") == "session/new"]
    return new[0], started


class McpServerContract(unittest.IsolatedAsyncioTestCase):
    SPECS = {"macOS: nc on the socket": account_runtime.mcp_spec(SOCKET),
             "Linux wall: nexus-sandbox dial": account_runtime.mcp_spec(SOCKET, WALL)}

    async def test_the_parents_session_new_is_an_mcp_server(self):
        for name, spec in self.SPECS.items():
            with self.subTest(name):
                params = await parent_params(spec)
                self.assertEqual(len(params["mcpServers"]), 1)
                self.assertTrue(mcp_server(params["mcpServers"][0]), params)

    async def test_the_workers_session_new_is_the_parents_shape(self):
        # The worker's real call (the bug's path): the same McpServer entry the parent's session has, for each way of
        # reaching the tools.
        for name, spec in self.SPECS.items():
            with self.subTest(name):
                parent = await parent_params(spec)
                child, _ = await worker_params(spec)
                self.assertTrue(all(mcp_server(e) for e in child["mcpServers"]), child)
                self.assertEqual(child["mcpServers"], parent["mcpServers"])
                self.assertEqual(child["cwd"], "/tmp/nexus-test-home/room")

    async def test_a_worker_with_no_command_given_reaches_the_socket_by_nc(self):
        child, _ = await worker_params(None)
        self.assertEqual(child["mcpServers"], [{"name": "nexus_project", **account_runtime.mcp_spec(SOCKET), "env": []}])

    def test_the_shape_of_2026_12_14_is_no_mcp_server(self):
        # The reversed witness: the worker's entry before the fix, mcp_spec's two fields, matches no variant.
        self.assertFalse(mcp_server(account_runtime.mcp_spec(SOCKET)))
        self.assertFalse(mcp_server(account_runtime.mcp_spec(SOCKET, WALL)))

    async def test_a_worker_in_a_linux_wall_has_the_parents_dial_descriptor(self):
        # In a Linux wall no unix socket is reachable: the worker's command takes the parent's dial descriptor
        # (grok_account._command refuses the project tools without one), and the process is passed it.
        _, started = await worker_params(account_runtime.mcp_spec(SOCKET, WALL), dial_fd=7)
        self.assertEqual(started["command"], {"project_socket": SOCKET, "dial_fd": 7})
        self.assertEqual(started["spawn"]["pass_fds"], (7,))
        _, started = await worker_params(account_runtime.mcp_spec(SOCKET))
        self.assertEqual(started["command"], {"project_socket": SOCKET, "dial_fd": None})
        self.assertEqual(started["spawn"]["pass_fds"], ())

    async def test_the_runner_hands_the_worker_its_bound_command_and_descriptor(self):
        seen = {}

        async def worker(task, **kw):
            seen.update(kw)
            return "done"

        runner = grok_batch.GrokBatchRunner(max_subagents=2)
        spec = account_runtime.mcp_spec(SOCKET, WALL)
        runner.bind_context(binary="grok", home=Path("/tmp/h"), cwd="/tmp/w", project_socket=SOCKET,
                            served_tools=set(), mcp=spec, dial_fd=9)
        with mock.patch.object(grok_batch, "_run_grok_worker_acp", worker):
            await runner.handle_tool({"action": "submit", "tasks": [{"id": "a", "prompt": "p"}]})
            await runner.handle_tool({"action": "wait", "all": True, "timeoutSeconds": 5})
        self.assertEqual((seen["mcp"], seen["dial_fd"]), (spec, 9))


FIXTURES = Path(__file__).resolve().parent / "fixtures"


class RoomMcpAtSessionOpen(unittest.IsolatedAsyncioTestCase):
    """The server names an Antigravity AI and its sub-agents list, by when the driver writes the room's MCP
    configuration. agy 1.6.1's recorded behaviour (fixtures/antigravity-1.6.1-mcp-server-names.json): with the room's
    .agents/mcp_config.json there as session/new or session/load is answered, agy renames the session's own server
    nexus_project_<hash> and the AI lists the tools twice (Emma, 2026-12-19/20: nexus_project and
    nexus_project_af5dc2d1, then _5be17800); written after, each lists nexus_project once; with none at all the
    sub-agents have no tools. A stand-in agy answers from that record: no process, socket, network or clock."""

    def setUp(self):
        self.cases = json.loads((FIXTURES / "antigravity-1.6.1-mcp-server-names.json").read_text())["cases"]
        self.room = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.room)
        self.agents = self.room / ".agents"
        self.config = self.agents / "mcp_config.json"

    def listed(self, session_server, room_config):
        """The recorded case: what agy lists given the session's server and when the room's configuration came."""
        [case] = [c for c in self.cases if c["session_server"] == session_server and c["room_config"] == room_config
                  and "resumed" not in c]
        return case

    async def opened(self, spec, *, resume=None, lost=False, stale=True):
        """backends.acp's Antigravity turn up to its session's open: whether the room's configuration was there when
        agy answered session/new or session/load, and what it holds after."""
        self.agents.mkdir(exist_ok=True)
        if stale:
            # A kept room's, from the host before (an older nexus wrote it as the room was set up, before agy started).
            self.config.write_text(json.dumps({"mcpServers": {"nexus_project": {"command": "/usr/bin/nc",
                                                                                 "args": ["-U", "/old/mcp"]}}}))
        seen = {}
        test = self

        class Rpc:
            events = []

            async def call(self, method, params, handle=None):
                if method == "initialize":
                    return {"agentCapabilities": {"promptCapabilities": {"embeddedContext": True},
                                                  "_meta": {"antigravity": {"systemPrompt": {"append": True}}}}}
                if method in ("session/new", "session/load"):
                    seen.setdefault("at_open", []).append(test.config.exists())
                    seen["method"] = method
                    seen["servers"] = [entry["name"] for entry in params["mcpServers"]]
                    if method == "session/load" and lost:
                        raise backends.Failure("Session not found", "session-not-found")
                    return {"sessionId": params.get("sessionId", "s-new"),
                            "_meta": {"antigravity": {"tier": {"id": "g1-pro-tier", "name": "Google AI Pro"}}}}
                raise AssertionError(f"unexpected {method}")

        def credential(*args):
            raise Sent()     # the first step after the session is open: what these tests read is done by then

        turn = SimpleNamespace(harness="antigravity", cwd=str(self.room), project_socket=SOCKET, mcp_spec=spec,
                               resume=resume, missing=lambda: None, instructions="", credential=credential)
        with mock.patch.object(backends, "generation", lambda *a: ""):
            try:
                await backends.acp(Rpc(), turn)
            except Sent:
                pass
        after = json.loads(self.config.read_text()) if self.config.exists() else None
        room_config = "at_open" if seen["at_open"][-1] else ("after_open" if after else "none")
        return seen, room_config, after

    async def test_ai_and_sub_agent_each_list_nexus_project_once(self):
        for name, spec in McpServerContract.SPECS.items():
            for resume, lost in ((None, False), ("s-old", False), ("s-gone", True)):
                with self.subTest(name, resume=resume, lost=lost):
                    seen, room_config, after = await self.opened(spec, resume=resume, lost=lost)
                    self.assertEqual(seen["method"], "session/load" if resume and not lost else "session/new")
                    self.assertEqual(seen["servers"], ["nexus_project"])
                    self.assertEqual(seen["at_open"], [False] * len(seen["at_open"]))
                    case = self.listed(True, room_config)
                    self.assertEqual(case["parent_first"], ["nexus_project"])
                    self.assertEqual(case["parent"], ["nexus_project"])
                    self.assertEqual(case["worker"], ["nexus_project"])
                    # The sub-agents' one source of the tools, the same command as the session's.
                    self.assertEqual(after, {"mcpServers": {"nexus_project": spec}})

    async def test_an_empty_room_gets_its_configuration_too(self):
        seen, room_config, after = await self.opened(account_runtime.mcp_spec(SOCKET), stale=False)
        self.assertEqual((seen["at_open"], room_config), ([False], "after_open"))
        self.assertEqual(after, {"mcpServers": {"nexus_project": account_runtime.mcp_spec(SOCKET)}})

    def test_the_record_holds_the_duplicate_and_the_lost_sub_agent_tools(self):
        # The reversed witnesses, in agy's own record: the configuration there at the open renames the session's
        # server (the duplicate); none at all leaves the sub-agents with no tool; no session server leaves the AI's
        # first request with none (nexus#2116).
        both = self.listed(True, "at_open")
        self.assertEqual(len(both["parent"]), 2)
        self.assertIn("nexus_project", both["parent"])
        self.assertRegex(next(n for n in both["parent"] if n != "nexus_project"), r"^nexus_project_[0-9a-f]{8}$")
        self.assertEqual(self.listed(True, "none")["worker"], [])
        self.assertEqual(self.listed(False, "at_open")["parent_first"], [])

    async def test_grok_writes_no_room_configuration(self):
        self.agents.mkdir()
        params = await parent_params(account_runtime.mcp_spec(SOCKET))
        self.assertEqual(len(params["mcpServers"]), 1)
        self.assertFalse(self.config.exists())


class RealGrok(unittest.IsolatedAsyncioTestCase):
    """A real `grok agent stdio` in a throwaway home, never signed in, through initialize and session/new with the params
    each path sends. Grok checks the params before the login: well-formed ones reach its "Authentication required",
    a malformed McpServer its -32602 "Invalid params". Nothing is prompted and no model is reached."""

    def setUp(self):
        self.binary = os.environ.get("NEXUS_TEST_GROK_BINARY") or shutil.which("grok")
        if not self.binary:
            self.fail("No grok on PATH (or NEXUS_TEST_GROK_BINARY): this test needs the real program.")
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.home = Path(directory.name).resolve()

    async def session_new(self, params):
        env = {"HOME": str(self.home), "PATH": "/usr/bin:/bin", "GROK_HOME": str(self.home / ".grok"),
               "TMPDIR": str(self.home)}
        proc = await asyncio.create_subprocess_exec(
            self.binary, "agent", "stdio", cwd=self.home, env=env,
            stdin=-1, stdout=-1, stderr=asyncio.subprocess.DEVNULL)
        try:
            async def call(rid, method, body):
                proc.stdin.write((json.dumps({"jsonrpc": "2.0", "id": rid, "method": method, "params": body})
                                  + "\n").encode())
                await proc.stdin.drain()
                while line := await proc.stdout.readline():
                    msg = json.loads(line)
                    if msg.get("id") == rid and "method" not in msg:
                        return msg
                self.fail(f"grok ended before answering {method}")

            init = await asyncio.wait_for(call(1, "initialize", {"protocolVersion": 1, "clientCapabilities": {}}), 60)
            self.assertIn("result", init, init)
            return await asyncio.wait_for(call(2, "session/new", {**params, "cwd": str(self.home)}), 60)
        finally:
            proc.kill()
            await proc.wait()

    def assert_taken(self, answer):
        error = answer.get("error") or {}
        self.assertNotEqual(error.get("code"), -32602, answer)
        self.assertTrue("result" in answer or error.get("message") == "Authentication required", answer)

    async def test_grok_takes_the_parents_and_the_workers_session_params(self):
        for name, spec in McpServerContract.SPECS.items():
            with self.subTest(name):
                self.assert_taken(await self.session_new(await parent_params(spec)))
                child, _ = await worker_params(spec)
                self.assert_taken(await self.session_new(child))

    async def test_grok_refuses_the_shape_of_2026_12_14(self):
        # The reversed witness on the real program: the worker's entry before the fix is refused as it was.
        answer = await self.session_new({"mcpServers": [account_runtime.mcp_spec(SOCKET)]})
        self.assertEqual(answer.get("error", {}).get("code"), -32602, answer)
        self.assertIn("McpServer", answer["error"].get("data", ""))


if __name__ == "__main__":
    unittest.main()
