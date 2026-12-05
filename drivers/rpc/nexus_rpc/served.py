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


def lever(key):
    """(default, ceiling) of tool `key`'s timeoutSeconds argument, in seconds, as tools.json's timeoutArg says: how long
    a call waits or runs when the AI names none, and the most it may ask for (roadmap t-fh-own-timeout). The tool's
    timeoutSeconds (its bound on the driver's wait) is the ceiling and a minute's margin."""
    arg = _TOOLS[key]["timeoutArg"]
    return arg["default"], arg["max"]
