"""The harness's own name for its session (nexus_rpc/harness_name.py; docs/driver-protocol.md `name`), from each
harness's recorded messages: in memory, no process, socket, network or clock."""
import asyncio
from collections import deque
import json
from pathlib import Path
import unittest

from nexus_rpc.driver import Rpc
from nexus_rpc.harness_name import HarnessName, name_of

FIXTURES = Path(__file__).resolve().parent / "fixtures"


def recorded(name, method):
    """Every (method, params) of `method` the harness sent in a recorded fixture, in order."""
    data = json.loads((FIXTURES / name).read_text())
    rows = data["messages"] if isinstance(data, dict) else data
    out = []
    for row in rows:
        if isinstance(row, list) and len(row) == 2 and row[0] == method:
            out.append((row[0], row[1]))
        elif isinstance(row, dict) and row.get("method") == method and "id" not in row:
            out.append((row["method"], row.get("params") or {}))
    return out


class Lines:
    def __init__(self):
        self.lines = []

    def __call__(self, kind, **fields):
        self.lines.append({"kind": kind, **fields})

    def names(self):
        return [m["text"] for m in self.lines if m["kind"] == "name"]


class NameOf(unittest.TestCase):
    def test_muse_names_its_session(self):
        [(method, params)] = recorded("muse-1.4.25-steer-wait.json", "session/nameChanged")
        self.assertEqual(name_of("muse", params["sessionId"], method, params), "rust-antares")
        self.assertIsNone(name_of("muse", "another-session", method, params))
        self.assertEqual(name_of("muse", "s", method, {"sessionId": "s", "name": None}), "")

    def test_acp_session_info_update_title(self):
        for fixture, harness, title in (("antigravity-1.5.16-subagent-spawn.json", "antigravity", "Probe"),
                                        ("grok-1.0.88-subagent-after-turn.json", "grok",
                                         "PARENT-TASK: Start a sub-agent to run hostname, then end your")):
            updates = [(m, p) for m, p in recorded(fixture, "session/update")
                       if p.get("update", {}).get("sessionUpdate") == "session_info_update"]
            self.assertTrue(updates, fixture)
            method, params = updates[0]
            self.assertEqual(name_of(harness, params["sessionId"], method, params), title)
        params = {"sessionId": "s", "update": {"sessionUpdate": "session_info_update", "title": None}}
        self.assertEqual(name_of("grok", "s", "session/update", params), "")
        params = {"sessionId": "s", "update": {"sessionUpdate": "session_info_update", "updatedAt": "now"}}
        self.assertIsNone(name_of("grok", "s", "session/update", params), "no title: unchanged")
        params = {"sessionId": "s", "update": {"sessionUpdate": "agent_message_chunk", "title": "x"}}
        self.assertIsNone(name_of("antigravity", "s", "session/update", params))

    def test_codex_thread_name(self):
        # Codex's own protocol (codex app-server generate-ts, 0.153.4): ThreadNameUpdatedNotification.
        method = "thread/name/updated"
        self.assertEqual(name_of("codex", "t1", method, {"threadId": "t1", "threadName": "Fix the build"}), "Fix the build")
        self.assertEqual(name_of("codex", "t1", method, {"threadId": "t1"}), "")
        self.assertIsNone(name_of("codex", "t1", method, {"threadId": "a-sub-agent", "threadName": "child"}))
        self.assertIsNone(name_of("codex", None, method, {"threadId": "t1", "threadName": "x"}), "no session yet")

    def test_a_harness_reads_only_its_own_kind(self):
        params = {"threadId": "t1", "threadName": "x"}
        self.assertIsNone(name_of("muse", "t1", "thread/name/updated", params))


class SaidOnce(unittest.TestCase):
    def test_said_when_changed_across_hosts_never_again(self):
        lines = Lines()
        names = HarnessName("codex", lines)
        names.thread({"id": "t1", "name": None})
        names.session("t1")
        self.assertEqual(lines.names(), [])
        names.thread({"id": "t1", "name": "  Fix   the build "})
        names.notification("thread/name/updated", {"threadId": "t1", "threadName": "Fix the build"})
        self.assertEqual(lines.names(), ["Fix the build"])
        names.notification("thread/name/updated", {"threadId": "t1", "threadName": "Ship it"})
        names.notification("thread/name/updated", {"threadId": "t1"})
        self.assertEqual(lines.names(), ["Fix the build", "Ship it", ""])
        names.session("t2")     # a new thread: the old one's names are not this session's
        names.notification("thread/name/updated", {"threadId": "t1", "threadName": "stale"})
        self.assertEqual(lines.names(), ["Fix the build", "Ship it", ""])


class Pipe:
    def __init__(self, messages):
        self.incoming = deque(json.dumps(m).encode() + b"\n" for m in messages)
        self.stdout = self.stdin = self

    def write(self, line):
        pass

    async def drain(self):
        pass

    async def readline(self):
        return self.incoming.popleft()


class ThroughTheRpc(unittest.TestCase):
    def test_every_notification_is_seen_once_in_a_call_or_an_event(self):
        lines = Lines()
        names = HarnessName("muse", lines)
        names.session("s")
        rpc = Rpc(Pipe([
            {"method": "session/nameChanged", "params": {"sessionId": "s", "name": "rust-antares"}},
            {"id": 1, "result": {}},
            {"method": "session/nameChanged", "params": {"sessionId": "s", "name": "physics"}},
        ]))
        rpc.names = names

        async def run():
            await rpc.call("turn/start", {})
            self.assertEqual(lines.names(), ["rust-antares"])
            method, _ = await rpc.event()       # the one the call kept: seen when read, not again
            self.assertEqual(method, "session/nameChanged")
            await rpc.event()
        asyncio.run(run())
        self.assertEqual(lines.names(), ["rust-antares", "physics"])


if __name__ == "__main__":
    unittest.main()
