"""The driver's `tools` check step (docs/driver-protocol.md, "Checking that a driver can start"): every tool this
driver can list, with every binding on, has a schema every harness takes. A harness builds its toolbox as a session
opens, and one tool it refuses ends every session before any turn (Emma, 2026-12-01: Antigravity refused
nexus_sprint's lookahead pattern, "advertises an invalid parameter schema"). So the check an install's canary runs
(docs/builds.md, "The canary") sees it before the build is kept, from the driver's own code, with nothing started.

The rules are the strictest harness's that a schema can break: arguments an object, and every pattern one Go's regexp
(RE2, Antigravity's) compiles: no lookaround, atomic group, backreference or possessive quantifier. The full
conformance (the 2020-12 metaschema, the Go MCP SDK, ECMAScript, Python's re) is the tool-schemas CI job's
(docs/ci-tiers.md, "Tool schemas"); this is the part a driver can say for itself at a start, in microseconds.
"""

import re

from . import bus_tool, project_tools

# Constructs Go's regexp lacks, as they appear in a pattern's text.
NOT_RE2 = (r"\(\?[=!]", r"\(\?<[=!]", r"\(\?>", r"(?<!\\)(?:\\\\)*\\[1-9]", r"(?<!\\)[*+?}]\+")

_ON = "/x"
_GRANT = "ada@127.0.0.1:6379"


def every_tool():
    """Every tool this driver can list: every binding on, the legacy bus send, and the bus tool's own server."""
    return (project_tools.listed_tools(shell=True, broker=_ON, toolkit_path=_ON, reserve=_ON, fleet_config=_ON,
                                       sprint=_ON, vault=_ON, cairn=_ON, roadmap=_ON, nova=_ON, sandbox=_ON,
                                       query_bus=True, native_send=True, source={"source": _ON}, house=True, ui=True,
                                       version=True, discord=True, bsky=True, mail=True)
            + project_tools.listed_tools(sender="ada")
            + bus_tool.respond(_GRANT, {"method": "tools/list"})["tools"])


def patterns(schema):
    """Every pattern in a schema, and every patternProperties key: by keyword, so a property named "pattern" is not."""
    if not isinstance(schema, dict):
        return
    if isinstance(schema.get("pattern"), str):
        yield schema["pattern"]
    if isinstance(schema.get("patternProperties"), dict):
        yield from schema["patternProperties"]
    for key, value in schema.items():
        if key in ("properties", "patternProperties", "$defs", "definitions", "dependentSchemas") and \
                isinstance(value, dict):
            for sub in value.values():
                yield from patterns(sub)
        elif key in ("items", "additionalProperties", "anyOf", "allOf", "oneOf", "prefixItems", "not",
                     "propertyNames", "contains", "if", "then", "else"):
            for sub in value if isinstance(value, list) else [value]:
                yield from patterns(sub)


def problems(tools):
    """One line for each tool a harness would refuse, naming the tool and why; empty when every one is taken."""
    found = []
    for tool in tools:
        schema = tool.get("inputSchema")
        if not isinstance(schema, dict) or schema.get("type") != "object":
            found.append(f"{tool.get('name')}: its arguments are not an object")
            continue
        for p in patterns(schema):
            if any(re.search(construct, p) for construct in NOT_RE2):
                found.append(f"{tool['name']}: the pattern {p!r} uses what Go's regexp (Antigravity's) lacks")
                break
    return found
