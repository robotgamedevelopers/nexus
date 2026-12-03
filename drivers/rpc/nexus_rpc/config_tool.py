"""Shared fleet inventory and history, with grants checked per write."""
from . import served
from .tool_helper import call as call_helper

NAME = "nexus_config"
TOOL = served.tool(NAME)

def call(context, arguments):
    helper, *binding = context
    return call_helper(helper, arguments, *binding, tool=NAME)
