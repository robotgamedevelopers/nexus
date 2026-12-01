"""Shared fleet inventory and history, with grants checked per write."""
from .tool_helper import call as call_helper

NAME = "nexus_config"
TOOL = {"name": NAME, "description": "This Nexus server's own fleet records (fleet-config, a store in the server's directory), not the fleet's registry: nova-config's machines, friends and the rest are nexus_registry's. Query the fleet records or change one with an explicit capability. Actions include machine, service, friend, harness, model, provider and rented followed by list, show, add, set or remove. Run operator-defined fleet jobs with action fleet apply, fleet status, or fleet cancel. Supply name (profile) and a unique runId; reuse the ID to retry. Use fleet targets to list approval digests for the inventory. Also supports fleet commit-guard (name is HEAD, a commit hash or a commit range in the session project), fleet rented (hourly costs and overdue rentals), history, inventory and friend watch (current directory).",
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        **{key: {"type": "string"} for key in ("action","kind","name","reason","since","runId")},
        "fields": {"type":"object","additionalProperties":{"type":"string"}},
        "after": {"type":"integer","minimum":0}, "waitSeconds": {"type":"integer","minimum":0,"maximum":8},
        "dryRun": {"type":"boolean"}, "limit": {"type":"integer","minimum":0}
    }}}

def call(context, arguments):
    helper, *binding = context
    return call_helper(helper, arguments, *binding)
