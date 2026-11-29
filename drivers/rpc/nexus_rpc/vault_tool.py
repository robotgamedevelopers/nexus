"""Account-bound encrypted vault operations."""
from .tool_helper import call as call_helper

NAME = "nexus_secrets"
TOOL = {
    "name": NAME, "description": "Use the selected account's vault. List names, request human entry, or use explicitly authorized seat, grant and named job operations.",
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        "action": {"type": "string", "enum": ["names", "init", "seat add", "seat list", "seat remove", "set", "grant", "exec"]},
        **{key: {"type": "string"} for key in ("name", "seat", "publicKey")},
        "names": {"type": "array", "items": {"type": "string"}},
    }},
}

def call(context, arguments):
    helper, slot = context
    return call_helper(helper, arguments, slot)
