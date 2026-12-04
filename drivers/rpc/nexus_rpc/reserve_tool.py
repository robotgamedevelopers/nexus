"""Machine reservations bound to the calling nexus session."""
from . import served
from .tool_helper import call as call_helper

NAME = "nexus_reserve"
TOOL = served.tool(NAME)


def call(context, arguments):
    helper, *binding = context
    return call_helper(helper, arguments, *binding, tool=NAME)
