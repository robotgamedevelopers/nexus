"""nexus_session_open in the RPC drivers: gating, validation, and session-open protocol wire flow."""
import asyncio
from types import SimpleNamespace
import unittest

from nexus_rpc import backends, driver, project_tools, session_open_tool
from nexus_rpc.codex_account import APPROVED_TOOLS


class Validation(unittest.TestCase):
    def test_offered_only_when_session_open_is_on(self):
        self.assertNotIn("nexus_session_open", [t["name"] for t in project_tools.listed_tools()])
        self.assertIn("nexus_session_open", [t["name"] for t in project_tools.listed_tools(session_open=object())])
        self.assertIn("nexus_session_open", APPROVED_TOOLS)
        for harness in ("codex", "grok", "muse", "antigravity"):
            turn = SimpleNamespace(harness=harness, session_open=False)
            self.assertNotIn("nexus_session_open", backends.served_methods(turn))
            turn.session_open = True
            self.assertIn("nexus_session_open", backends.served_methods(turn))

    def test_normalize_name_and_fields(self):
        self.assertEqual(
            session_open_tool.session_open_fields({
                "name": "  Hydrogen Pro  ",
                "brief": "  Verify Hydrogen Pro  ",
                "toolSummary": "Open Hydrogen Pro session",
            }),
            {"name": "hydrogen pro", "brief": "Verify Hydrogen Pro"},
        )
        for bad in [
            None,
            {"name": "   ", "brief": "ok"},
            {"name": "x" * 65, "brief": "ok"},
            {"name": "bad\nname", "brief": "ok"},
            {"name": "a‮b", "brief": "ok"},
            {"name": "a​b", "brief": "ok"},
            {"name": "ok", "brief": "   "},
            {"name": "ok", "brief": "hi", "extra": 1},
        ]:
            with self.assertRaises(session_open_tool.Refused):
                session_open_tool.session_open_fields(bad)


class Protocol(unittest.IsolatedAsyncioTestCase):
    async def test_session_open_request_writes_line_and_waits_for_bus_result(self):
        args = SimpleNamespace(harness="antigravity", model="", effort="high", cwd="/tmp")
        turn = driver.Turn(args, "start", 3)
        written = []
        orig_emit = driver.emit
        driver.emit = lambda kind, **fields: written.append({"kind": kind, **fields})
        try:
            call = asyncio.create_task(turn.session_open_request({"name": "  Hydrogen Pro ", "brief": "Check build"}))
            await asyncio.sleep(0)
            self.assertEqual(len(written), 1)
            msg = written[0]
            self.assertEqual(msg["kind"], "session-open")
            self.assertEqual(msg["turn"], 3)
            self.assertEqual(msg["name"], "hydrogen pro")
            self.assertEqual(msg["brief"], "Check build")
            turn.mail[msg["nonce"]].set_result({"receipt": 'opened session 9 ("hydrogen pro")', "error": ""})
            result = await call
            self.assertFalse(result["isError"])
            self.assertEqual(result["content"][0]["text"], 'opened session 9 ("hydrogen pro")')
        finally:
            driver.emit = orig_emit


if __name__ == "__main__":
    unittest.main()
