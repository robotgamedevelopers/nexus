import os
import tempfile
import unittest
from pathlib import Path

from nexus_rpc.project_tools import COMMAND, permission, workspace_root


class ProjectTests(unittest.TestCase):
    def test_only_the_registered_session_and_tool_get_one_time_permission(self):
        args = {"ServerName": "nexus_project", "ToolName": COMMAND, "Arguments": {"command": "pwd"}}
        call = {"name": "call_mcp_tool", "args": args, "rawInput": args.copy()}
        params = {"sessionId": "one", "toolCall": call, "options": [
            {"kind": "allow_always", "optionId": "always"}, {"kind": "allow_once", "optionId": "once"}]}
        self.assertEqual(permission(params, "one", {COMMAND}), {"outcome": "selected", "optionId": "once"})
        for session, tools in (("two", {COMMAND}), (None, {COMMAND}), ("one", set())):
            self.assertEqual(permission(params, session, tools), {"outcome": "cancelled"})
        call["rawInput"] = {"ServerName": "different"}
        self.assertEqual(permission(params, "one", {COMMAND}), {"outcome": "cancelled"})

        call["name"] = "mcp_nexus_project_project_shell"
        self.assertEqual(permission(params, "one", {COMMAND})["optionId"], "once")
        self.assertEqual(permission(params, "two", {COMMAND}), {"outcome": "cancelled"})
        call["name"] = "mcp_other_project_shell"
        self.assertEqual(permission(params, "one", {COMMAND}), {"outcome": "cancelled"})

    def test_overlapping_keep_out_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            self.assertEqual(workspace_root(str(root), []), root)
            for excluded in (root, root.parent, root / "private"):
                with self.assertRaises(ValueError):
                    workspace_root(str(root), [excluded])


class NativeBus(unittest.IsolatedAsyncioTestCase):
    async def test_conversation_mcp_lists_only_its_mail_tool_and_returns_the_receipt(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import project_tools

        calls = []

        async def send(args):
            calls.append(args)
            return {"content": [{"type": "text", "text": "receipt"}]}

        with tempfile.TemporaryDirectory() as tmp:
            async with project_tools(Path(tmp), None, [], native_send=send) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))

                async def request(method, params):
                    writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": params}).encode() + b"\n")
                    await writer.drain()
                    return json.loads(await asyncio.wait_for(reader.readline(), 3))

                try:
                    init = await request("initialize", {"protocolVersion": "2025-03-26"})
                    self.assertIn("tools", init["result"]["capabilities"])
                    tools = (await request("tools/list", {}))["result"]["tools"]
                    self.assertEqual([tool["name"] for tool in tools], ["nexus_bus_send"])
                    args = {"to": "emma", "subject": "Review", "body": "Ready?"}
                    answer = await request("tools/call", {"name": "nexus_bus_send", "arguments": args})
                    self.assertEqual(answer["result"]["content"][0]["text"], "receipt")
                    self.assertEqual(calls, [args])
                finally:
                    writer.close()
                    await writer.wait_closed()
            self.assertFalse(socket.exists())

class Roadmap(unittest.IsolatedAsyncioTestCase):
    @unittest.skipUnless(os.getenv("NEXUS_TEST_ROADMAP"), "requires built roadmap helper")
    async def test_roadmap_without_project_or_bus_grant(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import project_tools

        with tempfile.TemporaryDirectory() as home:
            async with project_tools(Path(home), None, [], roadmap=os.environ["NEXUS_TEST_ROADMAP"]) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))
                try:
                    async def request(method, params):
                        writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                                                 "params": params}).encode() + bytes([10]))
                        await writer.drain()
                        return json.loads(await reader.readline())["result"]
                    tools = (await request("tools/list", {}))["tools"]
                    self.assertEqual([tool["name"] for tool in tools], ["nexus_roadmap"])
                    result = await request("tools/call", {"name": "nexus_roadmap", "arguments": {"action": "example"}})
                    self.assertFalse(result["isError"])
                    self.assertIn(":task", result["content"][0]["text"])
                finally:
                    writer.close()
                    await writer.wait_closed()


class Cairn(unittest.IsolatedAsyncioTestCase):
    @unittest.skipUnless(os.getenv("NEXUS_TEST_CAIRN"), "requires built Cairn helper")
    async def test_notes_without_project_or_bus_grant(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import project_tools

        with tempfile.TemporaryDirectory() as home:
            async with project_tools(Path(home), None, [], cairn=(os.environ["NEXUS_TEST_CAIRN"], str(Path(home) / "notes"))) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))
                try:
                    async def request(method, params):
                        writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                                                 "params": params}).encode() + bytes([10]))
                        await writer.drain()
                        return json.loads(await reader.readline())["result"]
                    tools = (await request("tools/list", {}))["tools"]
                    self.assertEqual([tool["name"] for tool in tools], ["nexus_cairn"])
                    async def invoke(**args):
                        result = await request("tools/call", {"name": "nexus_cairn", "arguments": args})
                        self.assertFalse(result["isError"])
                        return result["content"][0]["text"]
                    words = "  Signal from a lantern.\n"
                    await invoke(action="append", entry="sample", text=words)
                    self.assertEqual(await invoke(action="receipt", entry="sample"), words)
                    self.assertIn("sample", await invoke(action="search", query="lantern"))
                finally:
                    writer.close()
                    await writer.wait_closed()


class Reserve(unittest.IsolatedAsyncioTestCase):
    @unittest.skipUnless(os.getenv("NEXUS_TEST_RESERVE"), "requires built reservation helper")
    async def test_reserve_without_project_or_bus_grant(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import project_tools

        with tempfile.TemporaryDirectory() as home:
            async with project_tools(Path(home), None, [], reserve=(os.environ["NEXUS_TEST_RESERVE"], str(Path(home) / "1"))) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))
                try:
                    async def request(method, params):
                        writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                                                 "params": params}).encode() + bytes([10]))
                        await writer.drain()
                        return json.loads(await reader.readline())["result"]
                    tools = (await request("tools/list", {}))["tools"]
                    self.assertEqual([tool["name"] for tool in tools], ["nexus_reserve"])
                    async def invoke(**args):
                        result = await request("tools/call", {"name": "nexus_reserve", "arguments": args})
                        self.assertFalse(result["isError"])
                        return result["content"][0]["text"]
                    hold = json.loads(await invoke(action="acquire", exclusive=True))
                    self.assertEqual(hold["state"], "held")
                    self.assertEqual(hold["available"], 0)
                    self.assertEqual(json.loads(await invoke(action="status"))["your_lease"], hold["your_lease"])
                    released = json.loads(await invoke(action="release", lease=hold["your_lease"]["token"]))
                    self.assertEqual(released["available"], 1)
                finally:
                    writer.close()
                    await writer.wait_closed()
