"""The shared tool cases (tests/driver/tool_cases.json), answered by this driver for Codex, Antigravity, Grok and Muse:
each tool is served, its schema takes the case's arguments, and the helper gets them as given with the server's binding
as its context. drivers/claude/test/unit/tool-cases.test.ts answers the same cases for Claude. Nothing runs: the
helper's process is a fake."""
import asyncio
import io
import json
import re
import subprocess
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import nova_tool, project_tools, reserve_tool, sprint_tool, tool_helper, toolkit, vault_tool

CASES = json.loads((Path(__file__).resolve().parents[2] / "tests" / "driver" / "tool_cases.json").read_text())
HELPER = "/srv/nexus/bin/nexus-helper"
PROJECT = "/w/aurora"


def accepts(schema, value):
    """Whether value meets the JSON-schema subset the tools use (object, required, additionalProperties false, type,
    enum, pattern, items, minimum and maximum, minItems and maxItems)."""
    kind = schema.get("type")
    if kind == "object":
        if not isinstance(value, dict) or any(k not in value for k in schema.get("required", [])):
            return False
        props = schema.get("properties", {})
        if schema.get("additionalProperties") is False and any(k not in props for k in value):
            return False
        return all(accepts(props[k], v) for k, v in value.items() if k in props)
    if kind == "string" and not isinstance(value, str):
        return False
    if kind == "boolean" and not isinstance(value, bool):
        return False
    if kind == "integer" and (not isinstance(value, int) or isinstance(value, bool)):
        return False
    if kind == "array":
        if not isinstance(value, list) or len(value) < schema.get("minItems", 0) or len(value) > schema.get("maxItems", len(value)):
            return False
        return all(accepts(schema.get("items", {}), v) for v in value)
    if "enum" in schema and value not in schema["enum"]:
        return False
    if "pattern" in schema and not re.search(schema["pattern"], value):
        return False
    if isinstance(value, (int, float)) and not isinstance(value, bool):
        if value < schema.get("minimum", value) or value > schema.get("maximum", value):
            return False
    return True


class SharedToolCases(unittest.TestCase):
    def setUp(self):
        b = CASES["binding"]
        self.bound = {
            "nexus_tools": lambda args: toolkit.call(HELPER, args),
            "nexus_reserve": lambda args: reserve_tool.call((HELPER, b["reserve"], b["ai"], PROJECT), args),
            "nexus_sprint": lambda args: sprint_tool.call((HELPER, b["ai"], b["services"], PROJECT), args),
            "nexus_secrets": lambda args: vault_tool.call((HELPER, b["vault"], PROJECT), args),
        }
        self.listed = {t["name"]: t for t in project_tools.listed_tools(
            toolkit_path=HELPER, reserve=(HELPER, b["reserve"]), sprint=(HELPER,), vault=(HELPER, b["vault"]),
            nova=HELPER, fleet_config=("/c", b["fleet"], b["ai"]))}

    def helper_call(self, case):
        """The helper's argv after mcp-call and the request it read, for one case."""
        if case["tool"] == "nexus_fleet":
            seen = {}

            async def run(command, body, progress, timeout=None):
                seen["argv"], seen["body"] = command, body
                return 0, "ok\n"
            b = CASES["binding"]
            result = asyncio.run(nova_tool.call(HELPER, None, case["tool"], case["arguments"], run=run,
                                                fleet=nova_tool.fleet_context(False, ("/c", b["fleet"], b["ai"]))))
            return result, seen["argv"][2:], json.loads(seen["body"])
        ran = subprocess.CompletedProcess([], 0, b"ok\n", b"")
        with mock.patch.object(tool_helper.subprocess, "run", return_value=ran) as run, \
                mock.patch.object(tool_helper.sys, "stderr", io.StringIO()):
            result = self.bound[case["tool"]](case["arguments"])
        return result, run.call_args.args[0][2:], json.loads(run.call_args.kwargs["input"])

    def test_every_case(self):
        for case in CASES["cases"]:
            with self.subTest(case["name"]):
                tool = self.listed.get(case["tool"])
                self.assertIsNotNone(tool, "not served")
                self.assertTrue(accepts(tool["inputSchema"], case["arguments"]), "the schema refuses the arguments")
                result, context, sent = self.helper_call(case)
                self.assertFalse(result["isError"], result)
                self.assertEqual(sent, case.get("sent", case["arguments"]))
                want = [PROJECT if c == "$project" else c for c in case["context"]]
                self.assertEqual(context[:len(want)], want)


def make_source(tmp, corpus=None):
    """The source folder the shared nexus_source cases read (tool_cases.json "source"): the fixture copied to
    <tmp>/source, its files outside it, its links and its large files. Returns the folder."""
    import os
    import shutil
    corpus = corpus or CASES["source"]
    tmp = Path(tmp)
    root = tmp / "source"
    shutil.copytree(Path(__file__).resolve().parents[2] / corpus["fixture"], root)
    for name, text in corpus["outside"].items():
        (tmp / name).write_text(text)
    for link, target in corpus["links"].items():
        os.symlink(target, root / link)
    for name, size in corpus["large"].items():
        (root / name).write_text("turn\n" * (size // 5 + 1))
    return root


class SharedSourceCases(unittest.TestCase):
    """nexus_source answers every shared case word for word, as the Claude driver does (tool-cases.test.ts)."""

    def test_every_source_case(self):
        import tempfile
        from nexus_rpc import house_tool
        corpus = CASES["source"]
        with tempfile.TemporaryDirectory() as tmp:
            source = {"source": str(make_source(tmp)), **corpus["server"]}
            tool = {t["name"]: t for t in project_tools.listed_tools(source=source)}["nexus_source"]
            for case in corpus["cases"]:
                with self.subTest(case["name"]):
                    if "want" in case:
                        self.assertTrue(accepts(tool["inputSchema"], case["arguments"]), "the schema refuses it")
                    result = house_tool.source_call(source, case["arguments"])
                    text = result["content"][0]["text"]
                    if "want" in case:
                        self.assertFalse(result["isError"], text)
                        self.assertEqual(text, case["want"])
                    else:
                        self.assertTrue(result["isError"], text)
                        if "error" in case:
                            self.assertEqual(text, case["error"])
                        else:
                            self.assertTrue(text.startswith(case["error_starts"]), text)
                        self.assertNotIn("\n", text)


if __name__ == "__main__":
    unittest.main()
