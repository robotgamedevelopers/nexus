"""Discover Nexus ports and inspect the packaged upstream reference."""
from .tool_helper import call

NAME = "nexus_tools"
TOOL = {"name": NAME, "description": "Compare upstream verbs with Nexus operations, read manuals, inspect fleet plays and the configuration schema, preview a named fleet play with plan, or check the packaged controller or host sandbox.",
        "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
            "action": {"type": "string", "enum": ["catalog", "help", "plays", "show", "schema", "plan", "check", "probe"]},
            "tool": {"type": "string", "enum": ["bus", "cairn", "config", "fleet", "reserve", "roadmap", "sandbox", "secrets", "sprint"]},
            "name": {"type": "string", "description": "Exact verb, help topic or bundled fleet play name"},
        }}}
