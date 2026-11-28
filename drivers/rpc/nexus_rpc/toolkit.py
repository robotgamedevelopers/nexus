"""Discover Nexus ports and inspect the packaged upstream reference."""
from .tool_helper import call

NAME = "nexus_tools"
TOOL = {"name": NAME, "description": "Compare upstream verbs with Nexus operations, read manuals, inspect fleet plays and the configuration schema, or check the host sandbox.",
        "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
            "action": {"type": "string", "enum": ["catalog", "help", "plays", "show", "schema", "check", "probe"]},
            "tool": {"type": "string", "enum": ["bus", "cairn", "config", "fleet", "reserve", "roadmap", "sandbox", "secrets"]},
            "name": {"type": "string", "description": "Exact verb, help topic or bundled fleet play name"},
        }}}
