"""Images at Muse's two boundaries: MSP turn input and the session's line-delimited MCP replies."""

import asyncio
import base64
from contextlib import nullcontext
import json
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import AsyncMock, Mock, patch

from nexus_rpc import backends, project_tools, result_cap
from nexus_rpc.tool_link import ToolLink

# One red pixel. Both routes must carry its bytes, in the vocabulary of the respective protocol.
PNG = bytes.fromhex("89504e470d0a1a0a0000000d4948445200000001000000010802000000907753de0000000c4944415408d763"
                    "f8cfc000000301010018dd8db00000000049454e44ae426082")
PAIR = bytes.fromhex("89504e470d0a1a0a0000000d49484452000000020000000108020000007b40e8dd0000000f49444154789c63"
                     "f8cfc0c0f09f010007ff01ff017f89a70000000049454e44ae426082")
B64 = base64.b64encode(PNG).decode("ascii")
PASTE = "incoming/0123456789abcdef01234567/pixel.png"
SECOND = "incoming/abcdef0123456789abcdef01/pair.png"


class MuseImages(unittest.IsolatedAsyncioTestCase):
    async def test_start_resume_and_steer(self):
        for resume in (None, "session"):
            with self.subTest(resume=resume):
                calls = []

                async def call(method, params=None, **kwargs):
                    calls.append((method, params))
                    if method in ("session/start", "session/resume"):
                        return {"session": {"sessionId": "session", "approvalMode": {"mode": backends.MUSE_APPROVAL}},
                                "viewCursor": "0"}
                    if method == "subagent/list":
                        return {"subagents": []}
                    if method == "turn/start":
                        return {"turnId": "turn"}

                async def steer(rpc, method, encode):
                    await rpc.call(method, encode("compare " + SECOND))

                rpc = SimpleNamespace(call=call, notify=AsyncMock(), event=AsyncMock(return_value=(
                    "turn/completed", {"sessionId": "session", "turnId": "turn", "terminal": "completed"})))
                turn = SimpleNamespace(harness="muse", account="fixture", model="fixture", effort="high",
                                       provider=SimpleNamespace(subscription_tier=AsyncMock(return_value="test")),
                                       credential=Mock(), sid="session", resume=resume, session=lambda sid: sid,
                                       missing=Mock(), project_socket="/fixture/mcp", args=SimpleNamespace(cwd="/work"),
                                       cwd="/work", instructions="instructions", prompt=PASTE, adopt=None, wake=False,
                                       steering=steer, steered_end=AsyncMock(), child_agents=Mock())
                pastes = [([(PASTE, "image/png", PNG)], [], []), ([(SECOND, "image/png", PAIR)], [], [])]
                with patch.object(backends, "refresh_choices", AsyncMock(return_value="fixture")), \
                        patch.object(backends, "uuid7", return_value="command"), \
                        patch.object(backends, "pasted_images", side_effect=pastes) as read:
                    await backends.muse(rpc, turn)
                self.assertEqual([c.args for c in read.call_args_list], [(PASTE, "/work"), ("compare " + SECOND, "/work")])
                # A duplicate command must fail even when both copies have identical image bytes.
                turns = [(method, params) for method, params in calls if method in ("turn/start", "turn/steer")]
                self.assertEqual([method for method, _ in turns], ["turn/start", "turn/steer"])
                (_, start), (_, steer_request) = turns
                session_method = "session/resume" if resume else "session/start"
                [session] = [params for method, params in calls if method == session_method]
                self.assertEqual(session["config"]["mcpServers"]["nexus"]["framing"], "lineDelimitedJson")
                image = {"type": "image", "mediaType": "image/png", "base64Data": B64, "width": 1, "height": 1}
                prefix = [] if resume else [{"type": "text", "text": "instructions\n\n"}]
                self.assertEqual(start["input"], prefix + [{"type": "text", "text": PASTE}, image])
                self.assertEqual(start["displayText"], PASTE)
                pair = {**image, "width": 2, "base64Data": base64.b64encode(PAIR).decode("ascii")}
                self.assertEqual(steer_request["input"], [{"type": "text", "text": "compare " + SECOND}, pair])

    async def test_mcp_image_survives_text_spill_and_reconnect(self):
        # Keep the actual project tool dispatcher, answer cap, reconnect note and JSON framing. The room,
        # connection, tool, and spill file are all in memory.
        image = {"type": "image", "mimeType": "image/png", "data": B64}
        text = "x" * (result_cap.CAP + 1)
        tool = AsyncMock(return_value={"content": [{"type": "text", "text": text}, image], "isError": False})
        spill = SimpleNamespace(limits=result_cap.DEFAULT_LIMITS, write=Mock(return_value="/work/answer"))
        link = ToolLink("muse", log=self.fail)
        link.unsaid = "tools reconnected"
        link.end()
        server = AsyncMock()
        server.close = Mock()
        reader = asyncio.StreamReader()
        reader.feed_data(json.dumps({"jsonrpc": "2.0", "id": 4, "method": "tools/call",
                                     "params": {"name": "nexus_ui", "arguments": {"action": "show"}}}).encode() + b"\n")
        reader.feed_eof()
        writer = Mock(drain=AsyncMock())
        with patch.object(asyncio, "start_unix_server", AsyncMock(return_value=server)) as listen, \
                patch.object(Path, "mkdir"), patch.object(Path, "resolve", lambda path: path), \
                patch.object(project_tools.tempfile, "mkdtemp", return_value="/fixture/room"), \
                patch.object(project_tools.tempfile, "TemporaryDirectory", side_effect=lambda **kw: nullcontext("/fixture")), \
                patch.object(project_tools, "room_named_or_removed", return_value=nullcontext()), \
                patch.object(project_tools, "write_project_agents"), patch.object(result_cap, "spill_for", return_value=spill):
            async with project_tools.project_tools(Path("/fixture"), None, [], ui=tool, link=link):
                await listen.await_args.args[0](reader, writer)
        spill.write.assert_called_once_with("nexus_ui", text)
        writer.write.assert_called_once()
        line, empty = writer.write.call_args.args[0].split(b"\n")
        self.assertEqual(empty, b"")
        reply = json.loads(line)
        self.assertEqual(reply["id"], 4)
        head, given, note = reply["result"]["content"]
        self.assertIn("/work/answer", head["text"])
        self.assertEqual(given, {"type": "image", "mimeType": "image/png", "data": B64})
        self.assertEqual(note, {"type": "text", "text": "tools reconnected"})
