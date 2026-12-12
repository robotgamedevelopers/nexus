"""nova-config inside nexus: the fleet's registry, through the account's secrets helper (tools/secrets/registry.go)."""
from . import served
from .tool_helper import call as call_helper

NAME = "nexus_registry"
TOOL = served.tool(NAME)


def call(context, arguments):
    helper, *binding = context
    if not isinstance(arguments, dict):
        return call_helper(helper, arguments, *binding, tool=NAME)
    return call_helper(helper, {**arguments, "action": "registry"}, *binding, tool=NAME)
