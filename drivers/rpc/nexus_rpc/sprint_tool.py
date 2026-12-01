"""nova-sprint's verbs as the calling AI, run on the host by nexus-sprint (tools/sprint)."""
from .tool_helper import call as call_helper

NAME = "nexus_sprint"
# A nova-sprint verb: one to three lowercase words, as `nova-sprint help` lists them, never the server's service verbs
# (run, worker, dash). tools/sprint/main.go is the authority; nova-sprint refuses a verb it does not know, so a verb it
# adds needs no change here.
VERB = r"^(?!(?:run|worker|dash)(?: |$))[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$"
TOOL = {
    "name": NAME,
    "description": "Run a nova-sprint verb as yourself: action is the verb (any verb `nova-sprint help` lists, e.g. take, finish, next, land, \"stream add\"; run, worker and dash are the server's services), args the rest of its command line (Nexus adds --as with your name: an --as naming you, as a next: line gives it, is dropped, and one naming anyone else is refused). It runs on the host with the sprint's own bus and store access, and returns nova-sprint's output and exit status unchanged. If your bus hook started again it hooks you in again, in the role you hooked in with through Nexus, for a verb that acts (never a read), and says so; it never hooks you in if you have not hooked in yourself (use the hook action). up and restore run without the store's passwords, in a run of their own that outlives the call: if one is still running when the call returns, call the same verb again to see how it stands and, once it has ended, its output and exit status. A file argument (a brief, a policy, a backup directory) is a path inside your own directory; a relative one is taken from it. stdin is the bus message for wake.",
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        "action": {"type": "string", "pattern": VERB},
        "args": {"type": "array", "maxItems": 256, "items": {"type": "string"}, "description": "The verb's arguments and flags, as nova-sprint help <verb> shows them, without --as"},
        "stdin": {"type": "string", "description": "The bus message for wake"},
    }},
}


def call(context, arguments):
    """context: the helper, then nexus-sprint's own context from the driver: [--admin] <AI> <services.json> [<dir>]."""
    helper, *binding = context
    return call_helper(helper, arguments, *binding)
