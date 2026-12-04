"""The AI's connection to its nexus tools across a harness's forfeit (nexus_rpc.tool_link, models/ToolLink.tla).

Unit tests: the harness's stream is fed in memory and the driver's writes are kept in a list; no process, no socket,
no clock."""

import asyncio
import json
import unittest

from nexus_rpc import driver, tool_link
from nexus_rpc.tool_link import RECONNECT, ToolLink, with_note

SID = "01a22ab2-9438-7a71-bafe-60104d55f3bc"


def forfeit(reason="operationTimeout", failed=0, session=SID):
    return {"jsonrpc": "2.0", "method": "mcpServer/forfeited",
            "params": {"sessionId": session, "server": "nexus", "reason": reason,
                       "consecutiveFailedReconnects": failed}}


class Harness:
    """A harness's stream to the driver, fed by the test, and what the driver wrote to it."""

    def __init__(self):
        self.lines = []
        self.reader = asyncio.StreamReader(limit=driver.RPC_LINE_LIMIT)
        harness = self

        class Stdin:
            def write(self, data):
                harness.lines.append(json.loads(data))

            async def drain(self):
                pass

        self.proc = type("Proc", (), {"stdout": self.reader, "stdin": Stdin()})()

    def feed(self, *messages):
        for m in messages:
            self.reader.feed_data(json.dumps(m).encode() + b"\n")


def setup(log):
    harness = Harness()
    rpc = driver.Rpc(harness.proc)
    link = ToolLink("muse", log=log.append)
    rpc.link = link
    link.attach(rpc.write, SID)
    return harness, rpc, link


class Forfeit(unittest.IsolatedAsyncioTestCase):
    async def test_a_forfeit_is_answered_with_a_reconnect_and_logged_with_its_cause(self):
        # 2026-12-01: a nexus_ssh call ran past Muse's per-call deadline; Muse forfeited the server and reconnected
        # only when told, and no one told it: every later call said "MCP stdio connection is closed" for hours.
        log = []
        harness, rpc, link = setup(log)
        harness.feed(forfeit(), {"jsonrpc": "2.0", "method": "turn/completed", "params": {"sessionId": SID}})
        msg = await rpc.read()
        # The forfeit is the driver's to handle: the turn's reader never sees it, and gets the next message.
        self.assertEqual(msg["method"], "turn/completed")
        self.assertEqual(harness.lines, [{"jsonrpc": "2.0", "id": f"{RECONNECT}1", "method": "mcpServer/reconnect",
                                          "params": {"sessionId": SID, "server": "nexus"}}])
        self.assertEqual(link.state, "reconnecting")
        self.assertIn("passed the harness's deadline", log[0])
        self.assertIn("operationTimeout", log[0])

        harness.feed({"jsonrpc": "2.0", "id": f"{RECONNECT}1", "result": {"reconnected": True}},
                     {"jsonrpc": "2.0", "method": "item/started", "params": {}})
        self.assertEqual((await rpc.read())["method"], "item/started")
        self.assertEqual(link.state, "up")
        self.assertEqual(link.drops, [(link.cause, "reconnected")])
        self.assertIn("up again (restarted)", log[-1])

        # The AI is told, once, with its next tool result.
        result = {"content": [{"type": "text", "text": "Exit 0"}]}
        told = with_note(result, link)
        self.assertEqual(told["content"][0], {"type": "text", "text": "Exit 0"})
        self.assertIn("dropped", told["content"][1]["text"])
        self.assertIn("reconnected it", told["content"][1]["text"])
        self.assertEqual(with_note(result, link), result)

    async def test_refused_reconnects_are_asked_again_then_the_link_is_down_and_the_host_replaced(self):
        log = []
        harness, rpc, link = setup(log)
        harness.feed(forfeit())
        for n in range(1, tool_link.RETRIES + 2):
            harness.feed({"jsonrpc": "2.0", "id": f"{RECONNECT}{n}",
                          "error": {"code": -32000, "message": "server failed to start"}})
        harness.feed({"jsonrpc": "2.0", "method": "turn/completed", "params": {}})
        await rpc.read()
        self.assertEqual([m["id"] for m in harness.lines],
                         [f"{RECONNECT}{n}" for n in range(1, tool_link.RETRIES + 2)])
        self.assertEqual(link.state, "down")
        self.assertIn("server failed to start", log[-1])
        # Nothing is said to the AI over tools that are down; the next turn's host is a new one.
        self.assertIsNone(link.unsaid)
        self.assertTrue(link.replace())

    async def test_a_drop_on_the_nexus_side_asks_the_harness_to_reconnect(self):
        log = []
        harness, rpc, link = setup(log)
        await link.dropped("ValueError: Expecting value")
        self.assertEqual(harness.lines[0]["method"], "mcpServer/reconnect")
        self.assertEqual(harness.lines[0]["params"], {"sessionId": SID, "server": "nexus"})
        self.assertIn("the nexus side of the connection failed: ValueError", log[0])
        # Muse answers reconnected: false for a server it still had up: the link is up.
        harness.feed({"jsonrpc": "2.0", "id": f"{RECONNECT}1", "result": {"reconnected": False}},
                     {"jsonrpc": "2.0", "method": "x", "params": {}})
        await rpc.read()
        self.assertEqual(link.state, "up")

    async def test_a_harness_that_cannot_be_told_has_its_host_replaced_at_the_next_turn(self):
        log = []
        link = ToolLink("grok", log=log.append)
        await link.dropped("RuntimeError: boom")
        self.assertEqual(link.state, "down")
        self.assertIn("grok cannot be told to reconnect", log[-1])
        self.assertTrue(link.replace())

    async def test_a_driver_without_a_link_passes_the_notice_on(self):
        # Codex, Grok and Antigravity hosts get no link on their Rpc: their notifications are theirs, as before.
        harness = Harness()
        rpc = driver.Rpc(harness.proc)
        harness.feed(forfeit())
        self.assertEqual((await rpc.read())["method"], "mcpServer/forfeited")
        self.assertEqual(harness.lines, [])


class Closed(unittest.IsolatedAsyncioTestCase):
    """The harness's end of its connection to the tools goes away with no notice (project_tools.serve_connection).
    Before 2026-12-03 the driver passed that over in silence, and a host kept or parked between turns (Antigravity
    parks after every turn) carried the dead connection into every later turn."""

    async def serve(self, link, lines=b""):
        from nexus_rpc.project_tools import serve_connection
        reader = asyncio.StreamReader()
        reader.feed_data(lines)
        reader.feed_eof()
        writer = type("W", (), {"write": lambda self, d: None, "drain": lambda self: asyncio.sleep(0),
                                "close": lambda self: None})()

        async def respond(msg, send):
            return {"jsonrpc": "2.0", "id": msg["id"], "result": {}}
        await serve_connection(reader, writer, respond, link)

    async def test_the_last_connection_ending_on_a_running_host_is_a_drop_logged_and_the_host_replaced(self):
        for harness in ("codex", "grok", "antigravity"):
            with self.subTest(harness):
                log = []
                link = ToolLink(harness, log=log.append)
                await self.serve(link)
                self.assertEqual(link.state, "down")
                self.assertIn("the harness closed its end of it", log[-1])
                self.assertIn("next turn ends this host", log[-1])
                self.assertTrue(link.replace())
                fresh = ToolLink(harness).carry(link)
                told = with_note({"content": []}, fresh)["content"][0]["text"]
                self.assertIn("started this turn in a new one with the tools back", told)

    async def test_muse_is_told_to_reconnect_at_once(self):
        log = []
        harness, rpc, link = setup(log)
        await self.serve(link)
        self.assertEqual(harness.lines[0]["method"], "mcpServer/reconnect")
        self.assertEqual(link.state, "reconnecting")
        # The forfeit that follows asks again; only the latest answer counts.
        harness.feed(forfeit(), {"jsonrpc": "2.0", "id": f"{RECONNECT}1", "result": {"reconnected": True}},
                     {"jsonrpc": "2.0", "id": f"{RECONNECT}2", "result": {"reconnected": False}},
                     {"jsonrpc": "2.0", "method": "x", "params": {}})
        await rpc.read()
        self.assertEqual(link.state, "up")

    async def test_a_connection_that_ends_while_another_is_open_or_with_the_host_is_no_drop(self):
        log = []
        link = ToolLink("grok", log=log.append)
        link.opened()   # another connection (a sub-agent's) stays open
        await self.serve(link)
        self.assertEqual((link.state, log), ("up", []))
        link.end()      # the driver ends the host: its connections end with it
        await self.serve(link)
        self.assertEqual((link.state, log), ("up", []))
        self.assertFalse(link.replace())

    async def test_a_muse_that_is_gone_is_not_asked_and_its_host_is_replaced(self):
        log = []

        async def gone(obj):
            raise BrokenPipeError(32, "Broken pipe")
        link = ToolLink("muse", log=log.append)
        link.attach(gone, SID)
        await self.serve(link)
        self.assertEqual(link.state, "down")
        self.assertIn("could not be asked to reconnect (BrokenPipeError)", log[-1])


if __name__ == "__main__":
    unittest.main()
