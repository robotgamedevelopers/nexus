"""Durable Cairn notes in the session selected by the server."""
from .tool_helper import call as call_helper

NAME = "nexus_cairn"
TOOL = {
    "name": NAME,
    "description": "Keep and search private notes for this Nexus session. Append with a stable entry ID, read its exact text with receipt, list recent IDs with index, or search by keywords.",
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        "action": {"type": "string", "enum": ["append", "receipt", "index", "search"]},
        "entry": {"type": "string", "description": "Note ID for append or receipt"},
        "text": {"type": "string", "description": "Exact note text to save with append"},
        "query": {"type": "string", "description": "Keywords for search"},
        "limit": {"type": "integer", "minimum": 1, "maximum": 100, "description": "Maximum index or search results (default 20)"},
    }},
}


def call(context, arguments):
    helper, store = context
    return call_helper(helper, arguments, store)
