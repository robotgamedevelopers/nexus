"""Check the published verb matrix. Supply pinned upstream binaries for a differential check."""
import argparse
import json
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent
ASSETS = ROOT / "assets"
PAGE = ROOT.parents[1] / "docs" / "nova-tools.md"
REV = "07c6fed583b731a8b2c285d771136d761da68002"
# The fleet plays follow their own pin, tools/fleet/stage.py's REV (tools/fleet/check_pin.py holds the packaged copies
# to it); nova-fleet's manual, plays and files are compared against a nova-fleet built at that commit.
FLEET_REV = re.search(r'^REV = "([0-9a-f]{40})"$', (ROOT.parents[1] / "tools/fleet/stage.py").read_text(), re.M).group(1)


def output(binary, *args):
    return subprocess.check_output([binary, *args]).decode()


def reference(bin_dir, rows, fleet_bin_dir=None):
    manuals = json.loads((ASSETS / "help.json").read_text())
    for tool, topics in manuals.items():
        binary = ((fleet_bin_dir or bin_dir) if tool == "fleet" else bin_dir) / ("nova-" + tool)
        help_text = output(binary, "help")
        if help_text != topics[""]:
            raise ValueError(f"{tool} manual changed")
        for topic, expected in topics.items():
            args = topic.split()
            if tool == "bus" and args[:1] == ["show"]:
                args = ["show"]
            if tool == "sandbox" and topic == "run":
                args = []
            if output(binary, "help", *args) != expected:
                raise ValueError(f"{tool} help {topic} changed")
        if tool in {"config", "cairn", "secrets", "roadmap"}:
            verbs = set(re.findall(r"^\s*nova-"+tool+r" ([a-z][\w-]*(?: [a-z][\w-]*)*)(?=\s|$)", help_text, re.M))
            if tool == "secrets":
                verbs.add("help")
        elif tool == "fleet":
            plays = output(binary, "plays")
            if plays != (ASSETS / "plays.txt").read_text():
                raise ValueError("fleet play list differs")
            for asset in (ASSETS / "fleet").iterdir():
                if output(binary, "show", asset.stem) != asset.read_text():
                    raise ValueError("fleet asset differs: " + asset.name)
            verbs = {line.split()[0] for line in plays.splitlines()} | {"plays","show","check","up","rented","commit-guard","help"}
        elif tool == "bus":
            verbs = {"hook","who","send","pending","show agents","show codex-agents","show codex-wake","help"}
        elif tool == "sandbox":
            verbs = {"run","check","probe","help"}
        elif tool == "reserve":
            verbs = {"run","set","status","help"}
        else:
            raise ValueError("unknown command: " + tool)
        indexed = {row["verb"] for row in rows if row["tool"] == tool}
        if verbs != indexed:
            raise ValueError(f"{tool} verb mismatch: {verbs ^ indexed}")
    if output(bin_dir / "nova-config", "schema") != (ASSETS / "schema.sql").read_text():
        raise ValueError("config schema differs")


def page(rows):
    lines = ["# Nova-tools in nexus", "", f"Reference: [nova-tools at {REV[:10]}](https://github.com/mas-bandwidth/nova-tools/tree/{REV}); the fleet plays at [{FLEET_REV[:10]}](https://github.com/mas-bandwidth/nova-tools/tree/{FLEET_REV}) (tools/fleet/stage.py, held by tools/fleet/check_pin.py).",
             "", "The MCP catalog and this page use the same manifest. Available means the operation is exposed. Adapted means nexus supplies its own session, storage or delivery semantics. Partial means only the described subset works. Pending verbs have no qualified nexus equivalent.",
             "", "Shared infrastructure changes require a capability granted to the specific AI by the operator. Discovery and upstream manuals do not confer permissions. See [the driver protocol](driver-protocol.md).",
             "", "To compare the packaged catalog with upstream, build the eight pinned commands (nova-fleet at the fleet pin), then run \x60python3 tools/toolkit/check_ports.py --bin-dir /path/to/binaries [--fleet-bin-dir /path/to/nova-fleet-dir]\x60. The check compares manuals, verbs, all shipped fleet resources and the config schema.", "",
             "## Adding a nova-* command as a nexus MCP tool", "",
             "Inside nexus the nexus MCP tools replace the nova-* commands, the same for every harness. Each command moves in one PR with these parts:", "",
             "1. The helper: \x60tools/<name>\x60, a Go program built beside nexus-server that answers \x60mcp-call <context>\x60 with a JSON request on standard input, calling the pinned nova-tools code rather than rewriting it, and keeping its exit codes and messages. Run a nova-* command only through the one indirection, \x60novaCommand\x60 (tools/secrets/registry.go), and reach a helper only through the shared callers below: never a path written into a tool. nexus is becoming one executable (Glenn: \"nexus is the app. It's the OS\"), and its own verbs will replace the helpers and the nova-* programs there alone.",
             "2. The tool: \x60drivers/rpc/nexus_rpc/<name>_tool.py\x60 (Codex, Antigravity, Grok, Muse) and \x60drivers/claude/src/<name>.ts\x60 (Claude), each a schema and a call through the shared helper caller (\x60tool_helper.py\x60, \x60tool-helper.ts\x60), which logs one line per call to the server log: \x60nexus-mcp: <helper> <action> exit <code>\x60, never an argument's value.",
             "3. The binding: the server passes the helper's path to the driver in its server message (\x60src/server/drivers.cpp\x60, \x60src/driver/protocol.cpp\x60).",
             "4. The steering: a row in \x60policy/launcher/nova_steer.star\x60. Every session's instructions then carry the command's tool, and the command run in a session's shell answers with one line naming the tool and exits 2. Verbs without a row still run the real command.",
             "5. The record: its rows in \x60tools/toolkit/assets/ports.json\x60, then \x60python3 tools/toolkit/check_ports.py --write-page\x60 for this page.",
             "6. The tests: a unit test per tool with a fake runner (argument mapping, error pass-through, and for secrets that no value reaches the AI or the log), red when planted; no real time, sockets, network or outside services.", "",
             "### After the thin wrapper: native, in server Starlark", "",
             "Glenn, 2026-11-29: nexus re-implements what AIs use of nova-tools and nova-sprint, so no nova-* program is needed, and it does so the way the client does its UI: \"We must stay true to this design philosophy we have developed in the nexus client w. starlark.\" A tool's behaviour (argument checks, refusals and their words, what to run, how the answer reads) is server Starlark under \x60policy/rules/server/\x60. It goes through the same engine, bundle, \x60nexus-policy apply\x60 (validated, atomic, rolled back by applying again) and reload as the client's UI, so changing a tool needs no new nexus binary and no restart. The C++ server gives that Starlark only small, generic primitives. Not a new Go program, and no more tool logic in a helper.", "",
             "- Only what AIs use, with the same behaviour and errors. The same test cases run against the thin wrapper and the Starlark version before each switch, and TLA+ covers anything with state.",
             "- Do first what removes the most dependencies. Each switch is reported so it can be deployed.",
             "- Starlark stays pure, as the server's rules are today: no host callbacks, metered steps. A tool is a short exchange. The server sends the event \x60tool.call\x60 (tool, arguments, AI, account, session directory). The module answers either \x60{\"reply\": text, \"error\": bool}\x60, or \x60{\"run\": [ops], \"then\": state}\x60, in which case the server runs the ops, each validated before the first runs, and sends \x60tool.step\x60 with \x60then\x60 and the ops' results, at most 16 times. The exchange is a state machine with a TLA+ model.",
             "- A secret's value never enters Starlark. Starlark names secrets, the primitive injects them into the one process it starts, and the same primitive replaces each value in that process's output with its name before Starlark or the log sees it. That keeps the guarantee in the binary, where a module cannot undo it. The refusals, mapping and shaping are Starlark.", "",
             "Primitives (\x60op\x60 values a module returns), and what exists today:", "",
             "| Primitive | What it does | Exists |",
             "| --- | --- | --- |",
             "| the exchange | a driver's tool call reaches the server, and its answer goes back by nonce, like \x60bus-send\x60/\x60bus-result\x60 | the pattern only: \x60BusSend\x60/\x60BusResult\x60 and \x60AskSecret\x60 in src/driver/protocol.h; tool calls go from the driver straight to a helper today |",
             "| server Starlark host, bundle, apply, reload | load \x60policy/rules/server.star\x60 and its modules, answer an event, hot-reload a new bundle | yes: src/policy/host.cpp, policy/native (the starlark crate), \x60nexus-policy apply server\x60; events such as \x60app.message\x60, \x60app.notice\x60, \x60long_turn_seconds\x60 |",
             "| plan validation | validate every op of an answer before running the first | yes for message plans (\x60messagePlan\x60, src/policy/application.h); tool ops need their own |",
             "| \x60exec\x60 | start argv in a directory with an environment, named secrets injected, a deadline, the process group stopped at it, output capped and secret values redacted; returns status and output | in Go only: tools/secrets/store_exec.go (runCommand, limitedBuffer, redact) |",
             "| \x60secrets.names\x60, \x60secrets.decrypt\x60 (for \x60exec\x60 only) | list a seat's names; open a seat's age-sealed sops file with the login's key, values kept in the binary | in Go only: tools/secrets (sops through the bundled nexus-sops); the server's own account files are src/server/secret_files.h |",
             "| \x60file.read\x60, \x60file.write\x60 | read or atomically replace a file under an allowed root (a store, a config) | partly: the server's durable store and its fs layer (src/store); nothing generic for modules |",
             "| \x60sql\x60 | one PostgreSQL statement or transaction with parameters, the password a named secret (the registry, the sprint store) | no: nexus_registry runs nova-config today |",
             "| \x60net.redis\x60 | a command on the fleet bus's Redis, the password a named secret | no: the server's bus listeners start a launcher that holds the Redis connection (src/server/bus_listener.cpp) |",
             "| \x60log\x60 | one server log line, never a value | yes: \x60Drivers::log\x60 and the drivers' \x60nexus-mcp:\x60 line |", ""]
    for tool in sorted({row["tool"] for row in rows}):
        lines += [f"## nova-{tool}", "", "| Upstream verb | Status | nexus operation | Scope | Evidence |", "| --- | --- | --- | --- | --- |"]
        for row in rows:
            if row["tool"] == tool:
                lines.append(f'| \x60{row["verb"]}\x60 | {row["status"]} | {row["nexus"] or "—"} | {row["scope"]} | {row["evidence"]} |')
        lines.append("")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin-dir", type=Path)
    parser.add_argument("--write-page", action="store_true")
    parser.add_argument("--fleet-bin-dir", type=Path, help="nova-fleet built at the fleet pin, when not in --bin-dir")
    args = parser.parse_args()
    rows = json.loads((ASSETS / "ports.json").read_text())
    if len({(r["tool"],r["verb"]) for r in rows}) != len(rows):
        raise ValueError("duplicate verb")
    for row in rows:
        if row["status"] not in {"available", "adapted", "partial", "pending"} or bool(row["nexus"]) != (row["status"] != "pending"):
            raise ValueError(f"invalid row: {row}")
        evidence = row["evidence"]
        if not row["scope"] or (evidence != "Inventory only" and not (ROOT.parents[1] / evidence).exists()):
            raise ValueError(f"missing scope or evidence: {row}")
    if args.bin_dir:
        reference(args.bin_dir, rows, args.fleet_bin_dir)
    expected = page(rows)
    if args.write_page:
        PAGE.write_text(expected)
    elif PAGE.read_text() != expected:
        raise ValueError("docs/nova-tools.md differs from MCP; regenerate with --write-page")
    print(f"{len(rows)} verbs across {len({r['tool'] for r in rows})} tools")

if __name__ == "__main__":
    main()
