"""Durable Cairn notes in the session selected by the server."""
from . import served
from .tool_helper import call as call_helper

NAME = "nexus_cairn"
TOOL = served.tool(NAME)


def call(context, arguments):
    helper, store, *rest = context   # rest: the session in the AI's own store and the previous store (docs/one-home.md)
    return call_helper(helper, arguments, store, *rest, tool=NAME)
