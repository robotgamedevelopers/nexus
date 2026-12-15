"""Every tool schema the rpc driver lists, dumped for tools/schemacheck, and every pattern in a dump compiled with
Python's re (docs/ci-tiers.md, "Tool schemas").

    python3 tool_schemas.py dump > rpc-tools.json
    python3 tool_schemas.py patterns DUMP...
    python3 tool_schemas.py plant DUMP OUT lookahead|ecma|python

dump prints, as JSON, what project_tools.listed_tools lists with every binding on (the native bus send among them),
again with the legacy bus send alone, and what the bus tool's own MCP server (bus_tool.respond) lists: Codex, Grok,
Muse and Antigravity are shown these. patterns compiles every `pattern` and `patternProperties` key of every schema in
each dump with re, one line per refusal on standard error, exit 1 when there is one. Nothing is started or reached:
the listings are data.

plant copies DUMP to OUT with nexus_sprint's action pattern replaced by one that exactly one engine refuses, for the
check's self-test (.github/tool-schemas.sh --selftest): lookahead, the pattern of 2026-11-30 that Go's regexp refuses
and stopped Emma; ecma, a Python named group ECMAScript refuses; python, a Unicode class Python's re refuses.
"""

import json
import re
import sys

from nexus_rpc import bus_tool, project_tools

_ON = "/x"
_GRANT = "ada@127.0.0.1:6379"


def listings():
    every = project_tools.listed_tools(shell=True, broker=_ON, toolkit_path=_ON, reserve=_ON, fleet_config=_ON,
                                       sprint=_ON, vault=_ON, cairn=_ON, roadmap=_ON, nova=_ON, sandbox=_ON,
                                       query_bus=True, native_send=True, ask_secret=True, health=True, ledger=_ON,
                                       source={"source": _ON}, house=True, ui=True, version=True, discord=True, bsky=True, mail=True,
                                       child_batch=True)
    return {
        "every-binding": every,
        "legacy-bus": project_tools.listed_tools(sender="ada"),
        "bus-server": bus_tool.respond(_GRANT, {"method": "tools/list"})["tools"],
    }


def dump():
    tools = []
    for listing, listed in listings().items():
        for tool in listed:
            tools.append({"source": "rpc", "listing": listing, "name": tool["name"],
                          "inputSchema": tool["inputSchema"]})
    return {"tools": tools}


_SCHEMA = {"items", "additionalProperties", "propertyNames", "not", "contains", "if", "then", "else",
           "unevaluatedProperties", "unevaluatedItems", "additionalItems", "contentSchema"}
_LISTS = {"anyOf", "allOf", "oneOf", "prefixItems"}
_MAPS = {"properties", "patternProperties", "$defs", "definitions", "dependentSchemas"}


def patterns(schema, path=""):
    """Every (where, pattern) in a schema, by keyword: a property named "pattern" is a name, never a pattern."""
    if not isinstance(schema, dict):
        return
    if isinstance(schema.get("pattern"), str):
        yield path + "/pattern", schema["pattern"]
    if isinstance(schema.get("patternProperties"), dict):
        for name in schema["patternProperties"]:
            yield path + "/patternProperties", name
    for key, value in schema.items():
        if key in _SCHEMA:
            if isinstance(value, list) and key == "items":
                for i, sub in enumerate(value):
                    yield from patterns(sub, f"{path}/{key}/{i}")
            else:
                yield from patterns(value, f"{path}/{key}")
        elif key in _LISTS and isinstance(value, list):
            for i, sub in enumerate(value):
                yield from patterns(sub, f"{path}/{key}/{i}")
        elif key in _MAPS and isinstance(value, dict):
            for name, sub in value.items():
                yield from patterns(sub, f"{path}/{key}/{name}")


def refusals(dumped):
    """Each pattern Python's re refuses, one line each."""
    out = []
    for tool in dumped["tools"]:
        for where, pattern in patterns(tool["inputSchema"]):
            try:
                re.compile(pattern)
            except re.error as e:
                out.append(f"{tool['source']} {tool['name']}: {where} {pattern!r}: Python's re refuses it: {e}")
    return out


PLANTS = {
    "lookahead": r"^(?!(?:run|worker|dash)(?: |$))[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$",
    "ecma": r"^(?P<verb>[a-z][a-z-]{0,31})$",
    "python": r"^\p{Ll}[a-z-]{0,31}$",
}


def plant(dumped, kind):
    planted = 0
    for tool in dumped["tools"]:
        action = tool["inputSchema"].get("properties", {}).get("action", {})
        if tool["name"] == "nexus_sprint" and "pattern" in action:
            action["pattern"] = PLANTS[kind]
            planted += 1
    if not planted:
        raise SystemExit("tool_schemas.py: no nexus_sprint action pattern to plant in")
    return dumped


def main(argv):
    if argv[:1] == ["plant"] and len(argv) == 4 and argv[3] in PLANTS:
        with open(argv[1], encoding="utf-8") as f:
            dumped = json.load(f)
        with open(argv[2], "w", encoding="utf-8") as f:
            json.dump(plant(dumped, argv[3]), f, indent=1)
        return 0
    if argv[:1] == ["dump"] and len(argv) == 1:
        print(json.dumps(dump(), indent=1))
        return 0
    if argv[:1] == ["patterns"] and len(argv) > 1:
        found = []
        count = 0
        for path in argv[1:]:
            with open(path, encoding="utf-8") as f:
                dumped = json.load(f)
            count += sum(1 for tool in dumped["tools"] for _ in patterns(tool["inputSchema"]))
            found += refusals(dumped)
        for line in found:
            print(line, file=sys.stderr)
        if found:
            return 1
        if count == 0:
            print("tool_schemas.py: no pattern in the dumps: nothing was checked", file=sys.stderr)
            return 1
        print(f"tool_schemas.py: {count} patterns, every one compiles with Python's re")
        return 0
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
