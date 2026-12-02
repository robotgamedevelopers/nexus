"""Machine reservations bound to the calling nexus session."""
from .tool_helper import call as call_helper

NAME = "nexus_reserve"
TOOL = {
    "name": NAME,
    "description": "Coordinate cooperating builds and profiling on this nexus host, in the nexus server's own pool (nova-reserve in a shell keeps a separate one; they do not exclude each other). Acquire before starting work. If busy, wait and try again. Renew before expiry or release, with lease set to your_lease.lease. Run an argv in the bound project with run (reserved) or sandbox (unreserved), without network. Every AI may run; the packaged wall is the gate. slots is the number of slots to take on acquire or run (default 1; the host's capacity is its own, set with set). A run's result is the command's own exit; no slot within waitSeconds is a distinct error (helper exit 75, a no-slot line).",
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        "action": {"type": "string", "enum": ["status", "acquire", "renew", "release", "set", "run", "sandbox"]},
        "argv": {"type":"array","minItems":1,"items":{"type":"string"}},
        "seconds":{"type":"integer","minimum":1,"maximum":7200},
        "waitSeconds":{"type":"integer","minimum":0,"maximum":3600},
        "slots": {"type": "integer", "minimum": 1, "maximum": 1024, "description": "Slots to take on acquire or run (default 1, up to the host capacity); the host capacity itself for set (requires reserve.set grant)"},
        "minutes": {"type": "integer", "minimum": 1, "maximum": 120, "description": "Lease duration on acquire or renew (default 15 minutes)"},
        "exclusive": {"type": "boolean", "description": "Acquire the whole host pool for a profiling run"},
        "lease": {"type": "string", "description": "your_lease.lease from acquire, for renew or release"},
    }},
}


def call(context, arguments):
    helper, *binding = context
    return call_helper(helper, arguments, *binding)
