"""Discover nexus ports and inspect the packaged upstream reference."""
from . import served
from .tool_helper import call as call_helper

NAME = "nexus_tools"
TOOL = served.tool(NAME)


def call(helper, arguments):
    return call_helper(helper, arguments, tool=NAME)
