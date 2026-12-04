"""The shared tool-link cases (tests/driver/tool_link_cases.json), answered by this driver for Codex, Grok, Antigravity
and Muse: each case's drop is played on the real ToolLink the way it comes (a harness connection that ends, through
project_tools.serve_connection; a Muse forfeit, through Rpc.read; a failure on the Nexus side), the tools are brought
back the way the harness has (Muse told to reconnect; any other harness's host replaced at the next turn, as
driver.Turn.run does), and the line the AI is given with its next tool result must be the case's.
drivers/claude/test/unit/tool-link-cases.test.ts answers the same cases for Claude. No process, no socket, no clock:
the connection and the harness's stream are fed in memory."""
import asyncio
import json
import unittest
from pathlib import Path

import test_driver
from nexus_rpc import driver
from nexus_rpc.project_tools import serve_connection
from nexus_rpc.tool_link import RECONNECT, RETRIES, ToolLink, note, with_note

CORPUS = json.loads((Path(__file__).resolve().parents[2] / "tests" / "driver" / "tool_link_cases.json").read_text())
# The harnesses the Claude driver answers (tool-link-cases.test.ts); every other harness of a case is this driver's.
ANSWERED_ELSEWHERE = {"claude"}
SID = "walk-session"
RESULT = {"content": [{"type": "text", "text": "ok"}]}


class Writer:
    def __init__(self):
        self.lines = []

    def write(self, data):
        self.lines.append(data)

    async def drain(self):
        pass

    def close(self):
        pass


class Broken:
    """A connection whose reading fails on the Nexus side."""

    async def readuntil(self, separator):
        raise RuntimeError("the reader broke")


async def respond(msg, send):
    return {"jsonrpc": "2.0", "id": msg["id"], "result": {}}


async def play(case):
    """The case's drop on a host that runs on, brought back as its harness can; answers the line the AI is given."""
    log, written = [], []

    async def write(obj):
        written.append(obj)

    link = ToolLink(case["harness"], log=log.append)
    if case["harness"] == "muse":
        link.attach(write, SID)
    cause = case["cause"]
    if cause.startswith("the harness ended the connection"):
        rpc_harness = type("Proc", (), {})()
        rpc_harness.stdout = asyncio.StreamReader()
        rpc_harness.stdin = None
        rpc = driver.Rpc(rpc_harness)
        rpc.link, rpc.write = link, write
        rpc_harness.stdout.feed_data(json.dumps({"jsonrpc": "2.0", "method": "mcpServer/forfeited", "params": {
            "sessionId": SID, "server": "nexus", "reason": "operationTimeout"}}).encode() + b"\n")
        rpc_harness.stdout.feed_eof()
        link.opened()
        try:
            await rpc.read()
        except driver.Failure:
            pass    # the end of the fed stream
    elif cause.startswith("the nexus side of the connection failed"):
        await serve_connection(Broken(), Writer(), respond, link)
    else:
        reader = asyncio.StreamReader()
        reader.feed_eof()
        await serve_connection(reader, Writer(), respond, link)
    assert log, "a drop is never silent"
    if case["outcome"] == "reconnected":
        assert written and written[-1]["method"] == "mcpServer/reconnect", written
        await link.answered({"id": written[-1]["id"], "result": {"reconnected": True}})
        return with_note(RESULT, link)["content"][-1]["text"]
    if case["harness"] == "muse":
        # Muse refuses every reconnect: asked again RETRIES times, then the link is down.
        for _ in range(RETRIES + 1):
            await link.answered({"id": f"{RECONNECT}{link.asked}", "error": {"message": "server failed to start"}})
    assert link.state == "down", link.state
    assert link.replace()
    fresh = ToolLink(case["harness"], log=log.append).carry(link)
    return with_note(RESULT, fresh)["content"][-1]["text"]


class ToolLinkCases(unittest.TestCase):
    def test_every_harness_has_its_ways_and_every_way_a_case(self):
        harnesses = set(test_driver.HARNESSES) | ANSWERED_ELSEWHERE
        self.assertEqual(set(CORPUS["ways"]), harnesses)
        shown = {(c["harness"], c["outcome"]) for c in CORPUS["cases"]}
        for harness, ways in CORPUS["ways"].items():
            for way in ways:
                self.assertIn((harness, way), shown)
        for case in CORPUS["cases"]:
            self.assertIn(case["outcome"], CORPUS["ways"][case["harness"]], case["name"])

    def test_the_line_is_the_same_words_for_every_harness(self):
        for case in CORPUS["cases"]:
            with self.subTest(case["name"]):
                self.assertEqual(note(case["outcome"], case["cause"]), case["line"])

    def test_every_case_of_this_drivers_harnesses(self):
        answered = 0
        for case in CORPUS["cases"]:
            if case["harness"] in ANSWERED_ELSEWHERE:
                continue
            answered += 1
            with self.subTest(case["name"]):
                self.assertEqual(asyncio.run(play(case)), case["line"])
        self.assertGreater(answered, 0)


if __name__ == "__main__":
    unittest.main()
