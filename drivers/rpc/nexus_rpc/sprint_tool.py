"""nova-sprint's verbs as the calling AI, run on the host by nexus-sprint (tools/sprint)."""
from .tool_helper import call as call_helper

NAME = "nexus_sprint"
# A nova-sprint verb: one to three lowercase words, as `nova-sprint help` lists them. tools/sprint/main.go is the
# authority and refuses the server's service verbs (run, worker, dash); nova-sprint refuses a verb it does not know, so a
# verb it adds needs no change here. The pattern is advertised to every harness, and Antigravity compiles it with Go's
# regexp (RE2): no lookaround, no backreference, or the AI's whole toolbox fails to build (2026-12-01).
VERB = r"^[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$"
TOOL = {
    "name": NAME,
    "description": "Run a nova-sprint verb as yourself: action is the verb (any verb `nova-sprint help` lists, e.g. take, finish, next, land, \"stream add\"; run, worker and dash are the server's services), args the rest of its command line without --as (Nexus adds your name). It runs on the host with the sprint's own bus and store access, and returns nova-sprint's output and exit status unchanged. It runs only the verb you ask for and never hooks you in, takes a seat or picks a role for you, and keeps a hook you made, in its role, when Nexus starts your bus hook again (a server restart): when a verb needs your sprint hook and yours is not current (you unhooked), it is refused with the hook call to make yourself if you mean to act; show, queue, check and next need no hook. A file argument (a brief, a policy, a backup directory) is a path inside your own directory; a relative one is taken from it. stdin is the bus message for wake. show (no record) and queue return a summary unless full is true; identity with no flags reads the sprint's identity for any AI.",
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        "action": {"type": "string", "pattern": VERB},
        "args": {"type": "array", "maxItems": 256, "items": {"type": "string"}, "description": "The verb's arguments and flags, as nova-sprint help <verb> shows them, without --as"},
        "stdin": {"type": "string", "description": "The bus message for wake"},
        "full": {"type": "boolean", "description": "show and queue: return nova-sprint's whole output; without it they return a summary of at most 16 KB"},
    }},
}


def call(context, arguments):
    """context: the helper, then nexus-sprint's own context from the driver: [--admin] <AI> <services.json> [<dir>]."""
    helper, *binding = context
    return call_helper(helper, arguments, *binding)
