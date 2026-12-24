"""Antigravity 1.5.30's own messages for an MCP call, replayed (fixtures/antigravity-1.5.30-mcp-*.json, recorded by
agy_permission_recorder.py against a scripted gateway, no Google login).

allow: under nexus's settings (mcp(*) asked) agy asks the client, and the call runs once allowed.
deny: under a deny of mcp(*), as nexus wrote before 2026-12-12, agy fails the call itself and never asks: Emma's
      worker tab ("Matches user-configured deny rule").
unanswered: agy set no timeout of its own on a permission request within the 900 s recorded: it held the call and the
      prompt open until the client cancelled, then failed the call unrun. Nothing is ever allowed by silence, and a
      prompt waits on an unanswered request: so the driver answers every one as it reads it."""

import asyncio
import json
import unittest
from collections import deque
from pathlib import Path

from nexus_rpc import antigravity_account as agy
from nexus_rpc import driver, project_tools

FIXTURES = Path(__file__).resolve().parent / "fixtures"


def recorded(name):
    return json.loads((FIXTURES / f"antigravity-1.5.30-mcp-{name}.json").read_text())


def statuses(fixture):
    """Each status agy gave its tool call, in order."""
    return [m[1]["update"].get("status") for m in fixture["messages"]
            if m[0] == "session/update" and m[1]["update"].get("sessionUpdate") in ("tool_call", "tool_call_update")]


def asks(fixture):
    return [m for m in fixture["messages"] if m[0] == "session/request_permission"]


class Pipe:
    """agy's side of the driver's RPC stream, fed the recorded messages."""

    def __init__(self, messages):
        self.sent = []
        self.incoming = deque(json.dumps(m).encode() + b"\n" for m in messages)
        self.stdout = self.stdin = self

    def write(self, line):
        self.sent.append(json.loads(line))

    async def drain(self):
        pass

    async def readline(self):
        if not self.incoming:
            raise AssertionError("driver read past the recorded fixture")
        return self.incoming.popleft()


class RecordedMcpPermission(unittest.TestCase):
    def test_nexus_settings_are_the_ones_agy_asked_under(self):
        allow = recorded("allow")
        self.assertEqual(json.loads(agy._SETTINGS), allow["settings"])
        self.assertEqual(recorded("unanswered")["settings"], allow["settings"])

    def test_allowed_call_is_asked_once_and_runs(self):
        allow = recorded("allow")
        [(_, params, ident)] = asks(allow)
        self.assertEqual(params["sessionId"], allow["session"])
        self.assertEqual(project_tools.permission(params, allow["session"], {"project_shell"}),
                         {"outcome": "selected", "optionId": "allow"})
        after = statuses(allow)
        self.assertEqual(after[-1], "completed")
        self.assertIn("pending", after)

    def test_a_denied_mcp_rule_fails_the_call_without_asking(self):
        deny = recorded("deny")
        self.assertIn("mcp(*)", deny["settings"]["permissions"]["deny"])
        self.assertNotIn("mcp(*)", json.loads(agy._SETTINGS)["permissions"].get("deny", []))
        self.assertEqual(asks(deny), [])
        self.assertEqual(statuses(deny)[-1], "failed")
        self.assertIn("Matches user-configured deny rule", json.dumps(deny["messages"]))

    def test_an_unanswered_ask_waits_for_the_client_and_never_runs(self):
        quiet = recorded("unanswered")
        [(_, params, _)] = asks(quiet)
        asked_at = next(t for t, method, *_ in quiet["timeline"] if method == "session/request_permission")
        after = [row for row in quiet["timeline"] if row[0] > asked_at]
        # Nothing but the title until the client's cancel, 900 s on; then the call fails, never completed.
        self.assertTrue(all(row[0] < 60 and row[2] == "session_info_update" or row[0] >= 900 for row in after))
        self.assertNotIn("completed", statuses(quiet))
        self.assertEqual(statuses(quiet)[-1], "failed")

    def test_the_driver_answers_the_recorded_ask_as_it_reads_it(self):
        allow = recorded("allow")
        first = allow["messages"].index(asks(allow)[0])
        lines = []
        for method, params, *ident in allow["messages"][first:first + 2]:
            lines.append({"jsonrpc": "2.0", "method": method, "params": params, **({"id": ident[0]} if ident else {})})
        pipe = Pipe(lines)
        rpc = driver.Rpc(pipe)
        rpc.project_session, rpc.project_methods = allow["session"], {"project_shell"}
        message = asyncio.run(rpc.read())
        self.assertEqual(message["method"], "session/update")
        self.assertEqual(pipe.sent, [{"jsonrpc": "2.0", "id": asks(allow)[0][2],
                                      "result": {"outcome": {"outcome": "selected", "optionId": "allow"}}}])

    def through_read(self, edit_each, count):
        """The recorded ask, `count` times over (each with its own id and call, then changed by `edit_each(i, params)`),
        then the next recorded update, through Rpc.read: what the driver wrote back, by request id."""
        allow = recorded("allow")
        method, params, ident = asks(allow)[0]
        after = allow["messages"][allow["messages"].index(asks(allow)[0]) + 1]
        lines = []
        for i in range(count):
            each = json.loads(json.dumps(params))
            each["toolCall"]["toolCallId"] += f"-{i}"
            edit_each(i, each)
            lines.append({"jsonrpc": "2.0", "id": f"{ident}-{i}", "method": method, "params": each})
        lines.append({"jsonrpc": "2.0", "method": after[0], "params": after[1]})
        pipe = Pipe(lines)
        rpc = driver.Rpc(pipe)
        rpc.project_session, rpc.project_methods = allow["session"], {"project_shell"}
        self.assertEqual(asyncio.run(rpc.read())["method"], "session/update")
        self.assertEqual([m["id"] for m in pipe.sent], [f"{ident}-{i}" for i in range(count)])
        return {m["id"]: m["result"]["outcome"] for m in pipe.sent}

    def test_two_asks_in_one_turn_are_each_answered(self):
        answers = self.through_read(lambda i, params: None, 2)
        self.assertEqual(list(answers.values()), [{"outcome": "selected", "optionId": "allow"}] * 2)

    def test_another_session_or_an_unserved_tool_is_refused(self):
        def edit(i, params):
            if i == 0:
                params["sessionId"] = "00000000-0000-4000-8000-000000000000"
            else:
                for where in (params["toolCall"]["args"], params["toolCall"]["rawInput"]):
                    where["ToolName"] = "nexus_unserved"
        answers = self.through_read(edit, 2)
        self.assertEqual(list(answers.values()), [{"outcome": "selected", "optionId": "deny"}] * 2)


if __name__ == "__main__":
    unittest.main()
