"""The Nexus MCP tools' schemas, from their one definition: tools.json beside this module (the Claude driver's build
copies the same file, drivers/claude/src/served.ts). A tool's name, description and inputSchema are written there and
nowhere else (test_served.py refuses a second copy); every pattern in it is checked
on every pull request by the harnesses' validators (.github/tool-schemas.sh, tools/schemacheck).
A key with a dot (nexus_bus_send.peer) is a variant of the tool named before the dot. A tool the driver runs a program
for has its timeoutSeconds there too: by action, "*" for every other (roadmap t-mn-11)."""
import copy
import json
from pathlib import Path

_TOOLS = json.loads((Path(__file__).with_name("tools.json")).read_text(encoding="utf-8"))


# A tool can share another tool's timeoutArg directly. With no action-specific bounds,
# its helper wait is the default plus its margin. Never publish this metadata in an MCP schema.
for _name, _spec in _TOOLS.items():
    if "timeoutFrom" in _spec:
        _source = _TOOLS[_spec["timeoutFrom"]]
        if "timeoutFrom" in _source or "timeoutArg" in _spec or "timeoutSeconds" in _spec:
            raise ValueError(f"tools.json needs one direct timeout source for {_name}")
        _spec["timeoutArg"] = _source["timeoutArg"]
    if "timeoutArg" in _spec and "timeoutSeconds" not in _spec:
        _arg = _spec["timeoutArg"]
        _spec["timeoutSeconds"] = {"*": _arg["default"] + _arg["margin"]}
        _field = _spec["inputSchema"]["properties"]["timeoutSeconds"]
        _field["description"] = _field["description"].replace("{default}", str(_arg["default"]))


def tool(key):
    """The MCP tool listing for `key`: {"name", "description", "inputSchema"}, a fresh copy each call."""
    spec = _TOOLS[key]
    return {"name": key.split(".")[0], "description": spec["description"], "inputSchema": copy.deepcopy(spec["inputSchema"])}


def keys():
    return list(_TOOLS)


def timeout(key, action=None):
    """How long a call of tool `key` with `action` may run (s), as tools.json says; a tool with none has no call to bound."""
    limits = _TOOLS[key]["timeoutSeconds"]
    return limits.get(action, limits["*"]) if isinstance(action, str) else limits["*"]


# No ceiling on the AI's own timeoutSeconds (Glenn, 2026-12-05: "A tool timeout should be whatever length of time you
# want to set. There doesn't need to be a limit."). FOREVER is only where a clock stops being able to count: a deadline
# past it (about 68 years) is the same as none, and is never an error. A call's wait is never cut before its own
# timeoutSeconds by nexus.
FOREVER = 2**31 - 1


def lever(key):
    """(default, margin) of tool `key`'s timeoutSeconds argument, in seconds, as tools.json's timeoutArg says: how long
    a call waits or runs when the AI names none, and how much longer than the call's own seconds the driver waits for
    its helper (roadmap t-fh-own-timeout). There is no ceiling."""
    arg = _TOOLS[key]["timeoutArg"]
    return arg["default"], arg["margin"]


def seconds(value, default, lowest=1):
    """The AI's timeoutSeconds: `default` when it names none (None), else a whole number of seconds from `lowest` up,
    of any size; ValueError, with words the AI can act on, for anything else."""
    if value is None:
        return default
    if isinstance(value, bool) or not isinstance(value, int) or value < lowest:
        raise ValueError(f"timeoutSeconds is a whole number of seconds, {lowest} or more (any length you want; there is "
                         f"no upper limit). It was {value!r}.")
    return value


def deadline(value):
    """A deadline a clock can hold (s): `value`, or FOREVER when it is longer (asyncio and subprocess turn it into a
    float, which a huge whole number would overflow). None is no deadline (a call with no default, nexus_ssh login)."""
    return None if value is None else min(value, FOREVER)


def wait(key, arguments):
    """How long the driver waits for a helper's call of `key` (s): tools.json's timeoutSeconds for its action, or the
    call's own timeoutSeconds and the tool's margin when that is longer, so the helper's own deadline answers first."""
    action = arguments.get("action") if isinstance(arguments, dict) else None
    bound = timeout(key, action)
    arg = _TOOLS[key].get("timeoutArg")
    asked = arguments.get("timeoutSeconds") if isinstance(arguments, dict) else None
    if arg and isinstance(asked, int) and not isinstance(asked, bool) and asked > 0:
        bound = max(bound, asked + arg["margin"])
    return deadline(bound)
