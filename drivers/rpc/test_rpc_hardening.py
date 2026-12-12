"""Regression tests for bounds, decoding, non-regular files, and malformed JSON-RPC in drivers/rpc/nexus_rpc."""
import asyncio
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import catalog, house_tool, nova_tool, project_tools, registry_tool, tool_helper


class NovaToolLongLineTests(unittest.IsolatedAsyncioTestCase):
    async def test_single_line_over_64kib_and_200kib_does_not_crash_stream_reader(self):
        # Default asyncio StreamReader limit is 64 KiB; a >64 KiB line without '\n' must not raise ValueError.
        script = "import sys; sys.stdout.buffer.write(b'A' * 200000); sys.stdout.buffer.flush()"
        seen = []

        async def progress(line):
            seen.append(line)

        code, text = await nova_tool._run([sys.executable, "-c", script], b"{}", progress)
        self.assertEqual(code, 0)
        self.assertTrue(text.startswith("[earlier output cut]\n"))
        self.assertLessEqual(len(text.encode()), nova_tool.KEEP + 64)
        self.assertEqual("".join(seen), "A" * 200000)


class ToolHelperHardeningTests(unittest.TestCase):
    def test_timeout_expired_returns_tool_error_and_logs_timeout(self):
        err = subprocess.TimeoutExpired(["/srv/nexus-cairn", "mcp-call"], 15)
        log = io.StringIO()
        with mock.patch.object(tool_helper.subprocess, "run", side_effect=err), \
                mock.patch.object(tool_helper.sys, "stderr", log):
            result = tool_helper.call("/srv/nexus-cairn", {"action": "search"}, tool="nexus_cairn")
        self.assertTrue(result["isError"])
        self.assertIn("timed out", result["content"][0]["text"])
        self.assertEqual(log.getvalue(), "nexus-mcp: nexus-cairn search exit timeout\n")

    def test_non_utf8_output_uses_replacement_instead_of_crashing(self):
        ran = subprocess.CompletedProcess([], 0, b"ok \xff\xfe end\n", b"")
        with mock.patch.object(tool_helper.subprocess, "run", return_value=ran), \
                mock.patch.object(tool_helper.sys, "stderr", io.StringIO()):
            result = tool_helper.call("/srv/nexus-cairn", {"action": "search"}, tool="nexus_cairn")
        self.assertFalse(result["isError"])
        self.assertIn("\ufffd", result["content"][0]["text"])

    def test_non_dict_arguments_do_not_crash_helper_or_registry(self):
        for bad in (None, [], "bad", 42):
            with self.subTest(bad=bad):
                res = tool_helper.call("/srv/nexus-cairn", bad, tool="nexus_cairn")
                self.assertTrue(res["isError"])
                reg = registry_tool.call(("/srv/nexus-secrets", "/srv/vault"), bad)
                self.assertTrue(reg["isError"])


class ProjectToolsMalformedJsonTests(unittest.IsolatedAsyncioTestCase):
    def test_permission_and_muse_choice_handle_malformed_params(self):
        for bad in (
            None,
            [],
            {"sessionId": "s", "toolCall": None, "options": None},
            {"sessionId": "s", "toolCall": {"name": "call_mcp_tool", "args": None}, "options": [None, "bad"]},
        ):
            with self.subTest(bad=bad):
                self.assertEqual(project_tools.permission(bad, "s", {"project_shell"}), {"outcome": "cancelled"})
        for bad in (None, [], {"sessionId": "s", "availableChoices": "bad"}, {"availableChoices": [None]}):
            with self.subTest(muse=bad):
                self.assertIsNone(project_tools.muse_choice(bad, "s", {"project_shell"}))

    async def test_mcp_server_handles_null_params_and_null_arguments_cleanly(self):
        with tempfile.TemporaryDirectory() as home:
            async with project_tools.project_tools(Path(home), None, [], sprint=("/bin/false", "ai", "/s"),
                                                   vault=("/bin/false", "/v"), nova="/bin/false") as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))
                try:
                    async def rpc(msg):
                        writer.write(json.dumps(msg).encode() + b"\n")
                        await writer.drain()
                        return json.loads(await asyncio.wait_for(reader.readline(), 5))

                    r1 = await rpc({"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": None})
                    self.assertEqual(r1["error"]["code"], -32601)

                    r2 = await rpc({"jsonrpc": "2.0", "id": 2, "method": "tools/call", "params": []})
                    self.assertEqual(r2["error"]["code"], -32602)

                    for idx, name in ((3, "nexus_sprint"), (4, "nexus_registry"), (5, "nexus_fleet")):
                        res = await rpc({"jsonrpc": "2.0", "id": idx, "method": "tools/call",
                                         "params": {"name": name, "arguments": None}})
                        self.assertIn("result", res, res)
                        self.assertTrue(res["result"]["isError"], res)
                finally:
                    writer.close()
                    await writer.wait_closed()

    async def test_shell_rejects_nul_byte_in_command(self):
        with mock.patch.object(project_tools.roots, "refusal", side_effect=AssertionError("should reject early")), \
                self.assertRaises(ValueError):
            await project_tools.shell("/bin/true", "/tmp", "/tmp", "echo ok\0bad")


class HouseToolFifoTests(unittest.TestCase):
    def test_read_and_grep_on_fifo_refuse_without_blocking(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "src"
            root.mkdir()
            (root / "NEXUS-SOURCE").write_text("commit abc\n")
            os.mkfifo(root / "pipe")
            read_res = house_tool.source_call({"source": str(root)}, {"action": "read", "path": "pipe"})
            self.assertTrue(read_res["isError"])
            self.assertIn("not a regular file", read_res["content"][0]["text"])
            grep_res = house_tool.source_call({"source": str(root)}, {"action": "grep", "pattern": "x", "path": "pipe"})
            self.assertFalse(grep_res["isError"])
            self.assertIn("No matches.", grep_res["content"][0]["text"])


class CatalogNullFieldsTests(unittest.TestCase):
    def test_acp_catalog_handles_null_lists(self):
        with tempfile.TemporaryDirectory() as home, mock.patch.dict(os.environ, {"HOME": home}):
            self.assertIsNone(catalog.acp_catalog("grok", {"configOptions": None, "models": None}))
            got = catalog.acp_catalog(
                "antigravity",
                {
                    "configOptions": [
                        {"category": "model", "currentValue": "m1", "options": [{"value": "m1"}]},
                        {"category": "thought_level", "options": None},
                    ],
                    "models": {"availableModels": None},
                },
            )
            self.assertEqual(got, "m1")


if __name__ == "__main__":
    unittest.main()
