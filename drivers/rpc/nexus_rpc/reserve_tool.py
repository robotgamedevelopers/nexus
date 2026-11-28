"""Machine reservations bound to the calling Nexus session."""
from .tool_helper import call as call_helper

NAME = "nexus_reserve"
TOOL = {
    "name": NAME,
    "description": "Coordinate cooperating builds and profiling on this Nexus host. Acquire before starting work. If busy, wait and try again. Renew before expiry or release with your lease token. One reservation per session.",
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        "action": {"type": "string", "enum": ["status", "acquire", "renew", "release", "set"]},
        "slots": {"type": "integer", "minimum": 1, "maximum": 1024, "description": "Capacity for set (requires reserve.set grant)"},
        "minutes": {"type": "integer", "minimum": 1, "maximum": 120, "description": "Lease duration on acquire or renew (default 15 minutes)"},
        "exclusive": {"type": "boolean", "description": "Acquire the whole host pool for a profiling run"},
        "lease": {"type": "string", "description": "Token from your_lease for renew or release"},
    }},
}


def call(context, arguments):
    helper, *binding = context
    return call_helper(helper, arguments, *binding)
