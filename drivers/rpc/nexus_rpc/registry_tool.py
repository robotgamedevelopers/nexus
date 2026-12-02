"""nova-config inside Nexus: the fleet's registry, through the account's secrets helper (tools/secrets/registry.go)."""
from .tool_helper import call as call_helper

NAME = "nexus_registry"
TOOL = {
    "name": NAME, "description": ("nova-config: the fleet's registry of machines, services, friends, harnesses, providers, "
        "models and rented machines, and its history. Give nova-config's arguments in args, e.g. [\"machine\", \"list\", \"--json\"], "
        "[\"rented\", \"set\", \"box\", \"--return_by\", \"2026-12-01T00:00:00Z\"] or [\"history\", \"--max\", \"20\"]; "
        "[\"help\"] lists every verb. Every AI may read: help, schema, inventory, history, <kind> list, <kind> show "
        "(friend watch streams, so it is refused: list again instead). inventory alone answers a small summary (each group and its hosts); [\"inventory\", \"--group\", <group>] "
        "or [\"inventory\", \"--hosts\", \"a,b\"] answers with just those hosts' variables, [\"inventory\", \"--host\", <name>] "
        "is one host's, and [\"inventory\", \"--list\"] is the whole inventory (over 100 KB). A write (add, set, remove) needs the admin mark or the registry.<kind>.<op> capability, and is "
        "recorded under your name; --pg, --actor and --output are set by Nexus. The output and exit status are "
        "nova-config's own."),
    "inputSchema": {"type": "object", "required": ["args"], "additionalProperties": False, "properties": {
        "args": {"type": "array", "items": {"type": "string"}, "minItems": 1, "description": "nova-config's arguments"},
        "timeoutSeconds": {"type": "integer", "minimum": 1, "maximum": 600},
    }},
}


def call(context, arguments):
    helper, *binding = context
    return call_helper(helper, {**arguments, "action": "registry"}, *binding)
