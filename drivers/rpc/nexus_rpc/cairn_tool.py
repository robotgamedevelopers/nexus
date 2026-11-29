"""Durable Cairn notes in the session selected by the server."""
from .tool_helper import call as call_helper

NAME = "nexus_cairn"
TOOL = {
    "name": NAME,
    "description": "Keep and search private notes for this Nexus session. Append with a stable entry ID, read its exact text with receipt, list recent IDs with index, or search by keywords.",
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        "action": {"type": "string", "enum": ["append", "receipt", "index", "search", "open", "stats", "check", "verify", "document-search", "self-talk", "version"]},
        "files": {"type": "object", "additionalProperties": {"type": "string"}, "description": "Relative Markdown filenames mapped to document text for inspection"},
        "links": {"type": "string", "enum": ["gate", "info"]},
        **{key: {"type": "array", "items": {"type": "string"}} for key in ("coverage", "frontmatter", "exclude", "exempt")},
        "entry": {"type": "string", "description": "Note ID for append or receipt"},
        "text": {"type": "string", "description": "Exact note or draft text for append, check or self-talk"},
        "query": {"type": "string", "description": "Keywords for search"},
        "limit": {"type": "integer", "minimum": 1, "maximum": 100, "description": "Maximum index or search results (default 20)"},
    }},
}


def call(context, arguments):
    helper, store = context
    return call_helper(helper, arguments, store)
