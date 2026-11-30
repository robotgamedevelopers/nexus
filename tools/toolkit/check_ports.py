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


def output(binary, *args):
    return subprocess.check_output([binary, *args]).decode()


def reference(bin_dir, rows):
    manuals = json.loads((ASSETS / "help.json").read_text())
    for tool, topics in manuals.items():
        binary = bin_dir / ("nova-" + tool)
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
    lines = ["# Nova-tools in Nexus", "", f"Reference: [nova-tools at {REV[:10]}](https://github.com/mas-bandwidth/nova-tools/tree/{REV}).",
             "", "The MCP catalog and this page use the same manifest. Available means the operation is exposed. Adapted means Nexus supplies its own session, storage or delivery semantics. Partial means only the described subset works. Pending verbs have no qualified Nexus equivalent.",
             "", "Shared infrastructure changes require a capability granted to the specific AI by the operator. Discovery and upstream manuals do not confer permissions. See [the driver protocol](driver-protocol.md).",
             "", "To compare the packaged catalog with upstream, build the eight pinned commands, then run \x60python3 tools/toolkit/check_ports.py --bin-dir /path/to/binaries\x60. The check compares manuals, verbs, all shipped fleet resources and the config schema.", "",
             "## Adding a nova-* command as a Nexus MCP tool", "",
             "Inside Nexus the nexus MCP tools replace the nova-* commands, the same for every harness. Each command moves in one PR with these parts:", "",
             "1. The helper: \x60tools/<name>\x60, a Go program built beside nexus-server that answers \x60mcp-call <context>\x60 with a JSON request on standard input, calling the pinned nova-tools code rather than rewriting it, and keeping its exit codes and messages. Run a nova-* command only through the one indirection, \x60novaCommand\x60 (tools/secrets/registry.go), and reach a helper only through the shared callers below: never a path written into a tool. Nexus is becoming one executable (Glenn: \"Nexus is the app. It's the OS\"), and its own verbs will replace the helpers and the nova-* programs there alone.",
             "2. The tool: \x60drivers/rpc/nexus_rpc/<name>_tool.py\x60 (Codex, Antigravity, Grok, Muse) and \x60drivers/claude/src/<name>.ts\x60 (Claude), each a schema and a call through the shared helper caller (\x60tool_helper.py\x60, \x60tool-helper.ts\x60), which logs one line per call to the server log: \x60nexus-mcp: <helper> <action> exit <code>\x60, never an argument's value.",
             "3. The binding: the server passes the helper's path to the driver in its server message (\x60src/server/drivers.cpp\x60, \x60src/driver/protocol.cpp\x60).",
             "4. The steering: a row in \x60policy/nova_steer.py\x60. Every session's instructions then carry the command's tool, and the command run in a session's shell answers with one line naming the tool and exits 2. Verbs without a row still run the real command.",
             "5. The record: its rows in \x60tools/toolkit/assets/ports.json\x60, then \x60python3 tools/toolkit/check_ports.py --write-page\x60 for this page.",
             "6. The tests: a unit test per tool with a fake runner (argument mapping, error pass-through, and for secrets that no value reaches the AI or the log), red when planted; no real time, sockets, network or outside services.", "",
             "### After the thin wrapper: native", "",
             "Glenn, 2026-11-29: Nexus re-implements what AIs use of nova-tools and nova-sprint, so no nova-* program is needed. Each wrapper's insides are replaced behind the same MCP tool and the same indirection:", "",
             "- Only what AIs use, with the same behaviour and the same errors. The same test cases run against the wrapper and the native code before the switch. TLA+ covers anything with state.",
             "- The behaviour lives in Starlark modules loaded at run time (like \x60policy/rules\x60, applied with \x60nexus-policy apply\x60 with validation and rollback, then hot-loaded), so a tool changes without a new Nexus binary or a restart. The binary gives the modules only generic primitives: the store, files, processes, network, secrets injection and logging.",
             "- Do first what removes the most dependencies. Each switch is reported so it can be deployed.", ""]
    for tool in sorted({row["tool"] for row in rows}):
        lines += [f"## nova-{tool}", "", "| Upstream verb | Status | Nexus operation | Scope | Evidence |", "| --- | --- | --- | --- | --- |"]
        for row in rows:
            if row["tool"] == tool:
                lines.append(f'| \x60{row["verb"]}\x60 | {row["status"]} | {row["nexus"] or "—"} | {row["scope"]} | {row["evidence"]} |')
        lines.append("")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin-dir", type=Path)
    parser.add_argument("--write-page", action="store_true")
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
        reference(args.bin_dir, rows)
    expected = page(rows)
    if args.write_page:
        PAGE.write_text(expected)
    elif PAGE.read_text() != expected:
        raise ValueError("docs/nova-tools.md differs from MCP; regenerate with --write-page")
    print(f"{len(rows)} verbs across {len({r['tool'] for r in rows})} tools")

if __name__ == "__main__":
    main()
