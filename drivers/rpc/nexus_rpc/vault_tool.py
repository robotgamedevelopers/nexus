"""Account-bound encrypted vault operations, and nova-secrets exec of the server login's store."""
from .tool_helper import call as call_helper

NAME = "nexus_secrets"
TOOL = {
    "name": NAME, "description": ("Use the account's secrets. exec is nova-secrets exec: it runs command (an argv) on the nexus server, in the "
        "session's directory or cwd, with only the secrets named in only added to its environment, and returns what it printed "
        "with each value it printed as-is replaced by its name, then SECRETS EXEC EXIT <status>. exec with command needs the "
        "secrets.exec capability: the admin AI has it; another AI only when the operator grants it. Also: list names, "
        "request human entry (set), and seat, grant and named job (name) operations."),
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        "action": {"type": "string", "enum": ["names", "init", "seat add", "seat list", "seat remove", "set", "grant", "exec"]},
        **{key: {"type": "string"} for key in ("name", "seat", "publicKey")},
        "names": {"type": "array", "items": {"type": "string"}},
        "only": {"type": "array", "items": {"type": "string"}, "description": "exec: the secret names to hand the command"},
        "command": {"type": "array", "items": {"type": "string"}, "minItems": 1, "description": "exec: the command and its arguments"},
        "cwd": {"type": "string", "description": "exec: an absolute directory to run in; the session's by default"},
        "timeoutSeconds": {"type": "integer", "minimum": 1, "maximum": 600, "description": "exec: stop the command after this long (default 120)"},
    }},
}

def call(context, arguments):
    helper, *binding = context
    return call_helper(helper, arguments, *binding)
