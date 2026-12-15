"""Every Nexus MCP tool's schema is defined once, in nexus_rpc/tools.json, and both drivers read it from there (Glenn,
2026-11-30: "There should be no second copies... one place for everything. everything in its place."). Emma's hang
that day came from a copy: nexus_sprint's pattern was fixed in one driver and not the other. These tests read the
drivers' sources and refuse a schema, a description or a tool() call written anywhere but tools.json."""
import json
import re
import unittest
from pathlib import Path

from nexus_rpc import served

HERE = Path(__file__).resolve().parent
RPC = HERE / "nexus_rpc"
CLAUDE = HERE.parent / "claude" / "src"
TOOLS = json.loads((RPC / "tools.json").read_text(encoding="utf-8"))


def sources():
    return sorted(RPC.glob("*.py")) + sorted(CLAUDE.glob("*.ts"))


class OneDefinition(unittest.TestCase):
    def test_no_driver_writes_an_input_schema(self):
        for path in sorted(RPC.glob("*.py")):
            text = path.read_text(encoding="utf-8")
            self.assertIsNone(re.search(r"""["']inputSchema["']\s*:\s*\{""", text), f"{path.name} writes an inputSchema")

    def test_every_claude_tool_takes_its_schema_from_served(self):
        for path in sorted(CLAUDE.glob("*.ts")):
            text = path.read_text(encoding="utf-8")
            for call in re.finditer(r"\btool\((?!\))\s*", text):
                self.assertTrue(text.startswith("...served(", call.end()), f"{path.name}: a tool() not made by served()")
            if path.name != "served.ts":
                self.assertNotIn("from 'zod'", text, f"{path.name} builds a zod schema of its own")

    def test_no_description_is_copied_into_a_driver(self):
        # A tool's description, or one of its parameters', lives only in tools.json.
        def described(node):
            if isinstance(node, dict):
                for key, value in node.items():
                    if key == "description" and isinstance(value, str):
                        yield value
                    yield from described(value)
        texts = {path: path.read_text(encoding="utf-8") for path in sources()}
        for key, spec in TOOLS.items():
            for words in described({"description": spec["description"], "inputSchema": spec["inputSchema"]}):
                probe = words[:60]
                for path, text in texts.items():
                    self.assertNotIn(probe, text, f"{path.name} copies {key}'s description: {probe!r}")

    def test_each_key_is_served(self):
        # No entry is left over: each is what the rpc driver lists, whole, with every binding on (tool_schemas, the
        # listings the tool-schemas check reads), and the Claude driver reads it by name (served()).
        import tool_schemas
        listed = [json.dumps(t, sort_keys=True) for listing in tool_schemas.listings().values() for t in listing]
        claude = "\n".join(path.read_text(encoding="utf-8") for path in sorted(CLAUDE.glob("*.ts")))
        for key in TOOLS:
            self.assertIn(json.dumps(served.tool(key), sort_keys=True), listed, key)
        for key in set(TOOLS) - {"project_shell", "nexus_health", "nexus_child_batch"}:
            # project_shell, nexus_health, and nexus_child_batch are rpc-harness tools; Claude has its own tools.
            self.assertRegex(claude, r"""served\(\s*(?:["']""" + re.escape(key) + r"""["']|kSecretToolName)""", key)

    def test_no_driver_hard_codes_a_tool_timeout(self):
        # Roadmap t-mn-11: a tool's timeout is tools.json's timeoutSeconds, read by served.timeout / servedTimeout.
        limits = {str(n) for spec in served._TOOLS.values() for n in spec.get("timeoutSeconds", {}).values() if n > 60}
        limits.add(str(served.lever("nexus_fleet")[0]))
        for path in sources():
            text = path.read_text(encoding="utf-8")
            for number in limits | {"10815000", "11 * 60"}:
                self.assertNotRegex(text, r"(?<![0-9])" + re.escape(number) + r"(?![0-9])", f"{path.name} hard-codes {number}")
        self.assertEqual(served.timeout("nexus_reserve", "run"), 10815)
        self.assertEqual(served.timeout("nexus_registry", "registry"), 615)
        self.assertEqual(served.timeout("nexus_secrets", "exec"), 615)
        self.assertEqual(served.timeout("nexus_secrets", "names"), 15)
        self.assertEqual(served.timeout("nexus_reserve", "status"), 15)
        self.assertEqual(served.timeout("nexus_sprint", "stream add"), 615)

    def test_nova_tools_share_one_timeout_policy(self):
        default, margin = served.lever("nexus_fleet")
        for name in ("nexus_fleet", "nexus_sandbox", "nexus_go_cache_clean"):
            with self.subTest(name=name):
                if name != "nexus_fleet":
                    self.assertEqual(TOOLS[name].get("timeoutFrom"), "nexus_fleet")
                    self.assertNotIn("timeoutArg", TOOLS[name])
                self.assertNotIn("timeoutSeconds", TOOLS[name])
                self.assertEqual(served.lever(name), (default, margin))
                self.assertEqual(served.wait(name, {}), default + margin)
                self.assertEqual(served.wait(name, {"timeoutSeconds": default + 1}), default + margin + 1)
                advertised = served.tool(name)
                self.assertIn(f"default {default}", advertised["inputSchema"]["properties"]["timeoutSeconds"]["description"])

    def test_the_planted_copy_is_refused(self):
        # The checks above refuse what they are for: a literal schema in Python and an inline zod shape.
        self.assertIsNotNone(re.search(r"""["']inputSchema["']\s*:\s*\{""", '{"name": "x", "inputSchema": {"type": "object"}}'))
        text = "tool('nexus_sprint', 'Run', {action: z.string()}, h)"
        self.assertFalse(text.startswith("...served(", re.search(r"\btool\((?!\))\s*", text).end()))

    def test_served_gives_a_fresh_copy(self):
        tool = served.tool("nexus_sprint")
        tool["inputSchema"]["properties"].clear()
        self.assertIn("action", served.tool("nexus_sprint")["inputSchema"]["properties"])
        self.assertEqual(served.tool("nexus_bus_send.peer")["name"], "nexus_bus_send")


if __name__ == "__main__":
    unittest.main()
