"""nova-sprint's verbs as the calling AI, run on the host by nexus-sprint (tools/sprint)."""
from .tool_helper import call as call_helper

NAME = "nexus_sprint"
# nova-sprint's verbs an AI runs as a worker or coordinator; tools/sprint/main.go is the authority and refuses others.
VERBS = ["next", "check", "up", "hook", "wake", "unhook", "help", "version", "take", "finish", "read", "report",
         "release", "beat", "show", "queue", "stream add", "stream set", "stream remove", "add", "judge", "land", "hold",
         "unhold", "retire", "priority", "drop", "relink", "replace", "policy set", "policy activate", "policy show",
         "policy check", "stop", "start", "stats reset", "identity", "backup", "restore", "clear"]
TOOL = {
    "name": NAME,
    "description": "Run a nova-sprint verb as yourself: action is the verb (as `nova-sprint help` lists it, e.g. take, finish, next, land, \"stream add\"), args the rest of its command line without --as (Nexus adds your name). It runs on the host with the sprint's own bus and store access, and returns nova-sprint's output and exit status unchanged. If your bus hook started again it hooks you in first and says so. A file argument (a brief, a policy) is an absolute path on this host. stdin is the bus message for wake.",
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        "action": {"type": "string", "enum": VERBS},
        "args": {"type": "array", "maxItems": 256, "items": {"type": "string"}, "description": "The verb's arguments and flags, as nova-sprint help <verb> shows them, without --as"},
        "stdin": {"type": "string", "description": "The bus message for wake"},
    }},
}


def call(context, arguments):
    helper, *binding = context
    return call_helper(helper, arguments, *binding)
