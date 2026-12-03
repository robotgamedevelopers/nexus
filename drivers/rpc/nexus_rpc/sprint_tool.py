"""nova-sprint's verbs as the calling AI, run on the host by nexus-sprint (tools/sprint)."""
from . import served
from .tool_helper import call as call_helper

NAME = "nexus_sprint"
# The action is a nova-sprint verb (tools.json's pattern): one to three lowercase words, as `nova-sprint help` lists
# them. tools/sprint/main.go is the authority and refuses the server's service verbs (run, worker, dash); nova-sprint
# refuses a verb it does not know, so a verb it adds needs no change here. The pattern is advertised to every harness,
# and Antigravity compiles it with Go's regexp (RE2): no lookaround, no backreference, or the AI's whole toolbox fails
# to build (2026-12-01).
TOOL = served.tool(NAME)


def call(context, arguments):
    """context: the helper, then nexus-sprint's own context from the driver: [--admin] <AI> <services.json> [<dir>]."""
    helper, *binding = context
    return call_helper(helper, arguments, *binding, tool=NAME)
