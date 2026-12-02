"""Discover Nexus ports and inspect the packaged upstream reference."""
from .tool_helper import call

NAME = "nexus_tools"
TOOL = {"name": NAME, "description": "Find every Nexus tool: help with no tool lists every nova-tools and nova-sprint verb by family with the nexus_* tool that runs it; help with a tool (a family) gives its manual, with name one verb's. Compare upstream verbs with Nexus operations (catalog: a per-family summary, or rows for a tool; full for every row), read manuals, inspect fleet plays and the configuration schema, preview a named fleet play with plan, or check the packaged controller or host sandbox.",
        "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
            "action": {"type": "string", "enum": ["catalog", "help", "plays", "show", "schema", "plan", "check", "probe"]},
            "tool": {"type": "string", "enum": ["bus", "cairn", "config", "fleet", "go-cache-clean", "reserve", "roadmap", "sandbox", "secrets", "sprint"], "description": "A family (a nova-* command); left out with help, the whole catalog"},
            "name": {"type": "string", "description": "Exact verb, help topic or bundled fleet play name"},
            "full": {"type": "boolean", "description": "catalog with no tool: every row, not the per-family summary; show or schema: the whole file, not its first 16 KB"},
        }}}
