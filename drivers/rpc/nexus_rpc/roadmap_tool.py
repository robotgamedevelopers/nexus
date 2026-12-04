"""Roadmap operations from the helper packaged beside nexus: document contents, or paths in the AI's project."""
from . import served
from .tool_helper import call as call_helper

NAME = "nexus_roadmap"
TOOL = served.tool(NAME)


def call(helper, arguments, project=None):
    """`project`: the AI's project directory, the root its paths are read and written under (tools/roadmap paths.go)."""
    return call_helper(helper, arguments, *([project] if project else []), tool=NAME)
