"""The fixed prompt and tool prefix each rpc-driver AI starts with, in tokens, printed as a table (roadmap t-fh-prefix).

    python3 prefix_table.py

What an AI is sent before its first user word, apart from what is its own (its home files, its memory index) and the
project's AGENTS.md (repo-sized: its tokens are printed on a line of their own): the nexus text the launcher and the
driver put in its startup context, and the name, description and input schema of every tool its harness lists with
every binding on (the most it is ever given). A token is estimated as one fourth of a UTF-8 byte, rounded up: a local
approximation, deterministic, not a vendor's tokenizer. Nothing is started, read from the network or called; the
Claude driver's own table is drivers/claude/test/unit/prefix.test.ts, counted the same way.
"""

import json
import sys
from pathlib import Path

from nexus_rpc import ai_dirs, driver, grok_account, muse_account, project_tools

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent.parent / "policy"))
import nova_steer  # noqa: E402  (the launcher's own module: the table every AI is given)

HARNESSES = ("codex", "grok", "antigravity", "muse")
# The accounts' model catalogs as they were read on 2026-12-18 (catalogs/accounts/<account>/<harness>.json), for the
# child types the startup context names (worker_types): Grok's one model and its efforts, and Muse's six models.
GROK_CATALOG = {"order": ["grok-4.7", "grok-4.7-build-fast", "grok-4.6", "grok-4.5"],
                "models": {"grok-4.7": ["xhigh", "high", "medium", "low"], "grok-4.7-build-fast": [], "grok-4.6": [],
                           "grok-4.5": []}}
_MUSE_EFFORTS = ["minimal", "low", "medium", "high", "xhigh", "max"]
MUSE_CATALOG = {"order": ["muse-wonder-1.0", "muse-wonder-full-1.0", "muse-ember-1.1", "muse-ember-1.0", "muse-spark-1.3",
                          "muse-spark-1.2"],
                "models": {"muse-wonder-1.0": _MUSE_EFFORTS, "muse-wonder-full-1.0": _MUSE_EFFORTS,
                           "muse-ember-1.1": _MUSE_EFFORTS, "muse-ember-1.0": _MUSE_EFFORTS,
                           "muse-spark-1.3": _MUSE_EFFORTS, "muse-spark-1.2": _MUSE_EFFORTS[:-1]}}
_ON = "/x"


def tokens(text):
    """The approximate tokens of `text`: ceil(UTF-8 bytes / 4)."""
    return -(-len(text.encode("utf-8")) // 4)


def listing(harness):
    """The tools a harness lists with every binding on: Codex has its own shell, so no project_shell."""
    return project_tools.listed_tools(shell=harness != "codex", broker=_ON, toolkit_path=_ON, reserve=_ON,
                                      fleet_config=_ON, sprint=_ON, vault=_ON, cairn=_ON, roadmap=_ON, nova=_ON,
                                      sandbox=_ON, query_bus=True, native_send=True, ask_secret=True, health=True,
                                      ledger=_ON, source={"source": _ON}, house=True, ui=True, version=True, discord=True, bsky=True, mail=True,
                                      child_batch=(harness == "grok"))


def tool_tokens(tools):
    return sum(tokens(json.dumps({"name": t["name"], "description": t.get("description", ""),
                                  "inputSchema": t.get("inputSchema", {})}, separators=(",", ":"))) for t in tools)


def startup_parts(harness):
    """The nexus text a sandboxed, non-admin AI of `harness` with a project, the native bus and a sender gets."""
    root = driver.Path(__file__).resolve().parent / "nexus_rpc"
    parts = {
        "launcher: nova tool table": nova_steer.instructions(),
        "driver: bus sender": driver.BUS_SENDER_LINE,
        "driver: native bus": driver.NATIVE_BUS_LINE,
        "driver: AI setup guide": (root / "ai-setup.txt").read_text(encoding="utf-8").strip(),
        "driver: file access rule": (root / "file-access-rule.txt").read_text(encoding="utf-8").strip(),
    }
    if harness == "codex":
        parts["driver: codex children"] = driver.codex_child_line()
    if harness != "codex":
        parts["driver: project and where it works"] = (driver.project_line("/work/ai") + ai_dirs.place_text("/work/ai", "/h/room"))
    if harness == "muse":
        parts["driver: muse shell and sub-agents"] = (driver.MUSE_SHELL_LINE
                                                       + muse_account.subagent_instructions(MUSE_CATALOG))
    if harness == "grok":
        parts["driver: grok tools and sub-agents"] = driver.GROK_TOOLS_LINE + grok_account.child_line(GROK_CATALOG)
    if harness == "antigravity":
        parts["driver: antigravity sub-agents"] = driver.ANTIGRAVITY_WORKER_LINE
    return parts


def table():
    """{harness: {"startup": n, "tools": n, "parts": {name: n}}}"""
    out = {}
    for harness in HARNESSES:
        parts = {name: tokens(text) for name, text in startup_parts(harness).items()}
        out[harness] = {"startup": sum(parts.values()), "tools": tool_tokens(listing(harness)), "parts": parts}
    return out


def agents_tokens():
    path = HERE.parent.parent / "AGENTS.md"
    return tokens(path.read_text(encoding="utf-8")) if path.is_file() else 0


def render(rows):
    lines = ["fixed prefix per rpc harness, approximate tokens (ceil(UTF-8 bytes / 4)), every binding on",
             f"{'harness':<12}{'startup':>9}{'tools':>9}{'total':>9}"]
    for harness, row in rows.items():
        lines.append(f"{harness:<12}{row['startup']:>9}{row['tools']:>9}{row['startup'] + row['tools']:>9}")
    lines.append("startup parts:")
    for harness, row in rows.items():
        lines.append(f"  {harness}: " + ", ".join(f"{name} {n}" for name, n in row["parts"].items()))
    lines.append(f"the project's AGENTS.md block, counted apart (given once per session to every harness): {agents_tokens()}")
    return "\n".join(lines)


if __name__ == "__main__":
    print(render(table()))
