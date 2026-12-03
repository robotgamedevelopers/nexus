"""Account-bound encrypted vault operations, and nova-secrets exec of the server login's store."""
from . import served
from .tool_helper import call as call_helper

NAME = "nexus_secrets"
TOOL = served.tool(NAME)

def call(context, arguments):
    helper, *binding = context
    return call_helper(helper, arguments, *binding, tool=NAME)
