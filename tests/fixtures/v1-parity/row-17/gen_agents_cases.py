#!/usr/bin/env python3
# Regenerates agents-cases.json from v1's own /agents code: it runs release v1.0.80's (6f6b54693; the same file as main 01058c7a)
# policy/rules/server/conversation.star `_text` (lines 5-8) and `_AGENTS_WORDS`.. `_agents_table` (lines 78-146)
# as Python (that Starlark is Python-compatible), on synthetic inputs, so each expected table is v1's exact output.
# Usage (from the repository root, with main's history present):
#   python3 -I tests/fixtures/v1-parity/row-17/gen_agents_cases.py > tests/fixtures/v1-parity/row-17/agents-cases.json
# The three cases taken from v1's tests/sync/sync_test.cpp (lines 1017-1086) are checked against v1's own literals.
import json
import subprocess
import sys

V1 = "6f6b54693"  # release v1.0.80; first run at main 01058c7a, where conversation.star is the same file


def v1_lines(first, last):
    text = subprocess.run(["git", "show", V1 + ":policy/rules/server/conversation.star"], check=True,
                          capture_output=True, text=True).stdout
    return "\n".join(text.split("\n")[first - 1:last])


def load():
    scope = {}
    exec(v1_lines(5, 8) + "\n" + v1_lines(78, 146), scope)
    return scope["_agents_table"]


# Each case: the v2-side inputs (the session's own model and effort, whether its turn is open, and the child-agents
# line as the driver reports it) and v1's resolved agent list (Hub: the own turn first, then each child, a child past
# the reported models being ("", "")). Catalog cases add v1's catalog.
CASES = [
    {"name": "nothing_at_work", "source": "sync_test.cpp:1017",
     "session": {"model": "m1", "effort": "high"}, "turn_open": False,
     "children": {"count": 0, "models": [], "efforts": []}},
    {"name": "mixed_models_and_efforts", "source": "sync_test.cpp:1018-1031",
     "session": {"model": "m1", "effort": "high"}, "turn_open": True,
     "children": {"count": 6,
                  "models": ["claude-opus-5-5", "claude-opus-5-5", "claude-sonnet-5-5", "", "grok-4", "claude-opus-5-5"],
                  "efforts": ["high", "medium", "low", "", "", "medium"]}},
    {"name": "no_effort_reported_ties_by_name", "source": "sync_test.cpp:1032-1036",
     "session": {"model": "m1", "effort": "high"}, "turn_open": False,
     "children": {"count": 2, "models": ["grok-4", "grok-3"], "efforts": []}},
    {"name": "own_turn_only", "source": "conversation.star:105-146",
     "session": {"model": "gpt-5.5-codex", "effort": "medium"}, "turn_open": True,
     "children": {"count": 0, "models": [], "efforts": []}},
    {"name": "short_model_names", "source": "conversation.star:87-97 (_short_model)",
     "session": {"model": "claude-opus-5-5[1m]", "effort": "xhigh"}, "turn_open": True,
     "children": {"count": 3, "models": ["claude-haiku-4-5-20251001", "claude-sonnet-5-5", "claude-opus-5-5"],
                  "efforts": ["low", "", "xhigh"]}},
    {"name": "effort_order_and_unlisted_level", "source": "conversation.star:85,129-135",
     "session": {"model": "gpt-5.5-codex", "effort": "max"}, "turn_open": True,
     "children": {"count": 4, "models": ["gpt-5.5-codex", "gpt-5.5-codex", "gpt-5.5-codex", "gpt-5.5-codex"],
                  "efforts": ["turbo", "minimal", "none", "max"]}},
    {"name": "markdown_escaped_model_name", "source": "conversation.star:5-8,140 (_text)",
     "session": {"model": "", "effort": ""}, "turn_open": False,
     "children": {"count": 2, "models": ["my_model*2", "my_model*2"], "efforts": []}},
    {"name": "children_past_reported_models", "source": "hub.cpp:2538-2544",
     "session": {"model": "grok-4", "effort": ""}, "turn_open": True,
     "children": {"count": 3, "models": ["grok-4"], "efforts": []}},
]

# v1's sync_test literals for its three Hub cases (catalog cases are v1's literals only: the effective model and
# effort there come from Hub's catalog walk, hub.cpp:2426-2537, not from the table code run here).
V1_LITERALS = {
    "nothing_at_work": "No agents at work",
    "mixed_models_and_efforts":
        "| Model | Agents | low | medium | high | — |\n"
        "|:--|:-:|:-:|:-:|:-:|:-:|\n"
        "| Opus 5.5 | 3 |  | 2 | 1 |  |\n"
        "| Sonnet 5.5 | 1 | 1 |  |  |  |\n"
        "| grok-4 | 1 |  |  |  | 1 |\n"
        "| m1 | 1 |  |  | 1 |  |\n"
        "| — | 1 |  |  |  | 1 |\n"
        "| **Total** | ==**7**== | **1** | **2** | **2** | **2** |",
    "no_effort_reported_ties_by_name":
        "| Model | Agents |\n|:--|:-:|\n| grok-3 | 1 |\n| grok-4 | 1 |\n| **Total** | ==**2**== |",
}

CATALOG_CASES = [
    {"name": "muse_default_model_from_catalog", "source": "sync_test.cpp:1040-1071",
     "harness": "muse",
     "catalog": [{"id": "muse-wonder-1.0", "efforts": ["minimal", "low", "medium", "high", "xhigh", "max"]},
                 {"id": "muse-spark-1.3", "efforts": ["minimal", "low", "medium", "high", "xhigh", "max"]}],
     "session": {"model": "", "effort": ""}, "turn_open": True,
     "children": {"count": 100, "models": ["muse-spark-1.3"] * 100, "efforts": ["medium"] * 100},
     "expected":
         "| Model | Agents | medium | high |\n"
         "|:--|:-:|:-:|:-:|\n"
         "| muse-spark-1.3 | 100 | 100 |  |\n"
         "| muse-wonder-1.0 | 1 |  | 1 |\n"
         "| **Total** | ==**101**== | **100** | **1** |"},
    {"name": "antigravity_family_model_and_overflow", "source": "sync_test.cpp:1073-1086",
     "harness": "antigravity",
     "catalog": [{"id": "gemini-4-neon", "efforts": ["low", "medium", "high", "xhigh"], "default_effort": "high"},
                 {"id": "gemini-4-carbon", "efforts": ["low", "medium", "high"], "default_effort": "high"},
                 {"id": "gemini-4-hydrogen", "efforts": ["low", "medium", "high", "xhigh"], "default_effort": "high"}],
     "session": {"model": "gemini", "effort": ""}, "turn_open": True,
     "children": {"count": 1050, "models": ["gemini-4-hydrogen"] * 1024, "efforts": ["high"] * 1024},
     "expected":
         "| Model | Agents | high | — |\n"
         "|:--|:-:|:-:|:-:|\n"
         "| gemini-4-hydrogen | 1024 | 1024 |  |\n"
         "| — | 26 |  | 26 |\n"
         "| gemini-4-neon | 1 | 1 |  |\n"
         "| **Total** | ==**1051**== | **1025** | **26** |"},
]


def agents_of(case):
    agents = []
    if case["turn_open"]:
        agents.append({"model": case["session"]["model"], "effort": case["session"]["effort"]})
    kids = case["children"]
    for i in range(kids["count"]):
        agents.append({"model": kids["models"][i] if i < len(kids["models"]) else "",
                       "effort": kids["efforts"][i] if i < len(kids["efforts"]) else ""})
    return agents


def runs_of(children):
    # The child-agents line in runs: [model, effort, n] in order over the reported positions (models / efforts
    # padded with "" to the longer); positions past them, up to count, are unreported (v1: ("", "")).
    models, efforts = children["models"], children["efforts"]
    width = max(len(models), len(efforts))
    runs = []
    for i in range(width):
        pair = [models[i] if i < len(models) else "", efforts[i] if i < len(efforts) else ""]
        if runs and runs[-1][:2] == pair:
            runs[-1][2] += 1
        else:
            runs.append(pair + [1])
    return {"count": children["count"], "runs": runs}


def main():
    table = load()
    out = []
    for case in CASES:
        expected = table({"agents": agents_of(case)})
        if case["name"] in V1_LITERALS and V1_LITERALS[case["name"]] != expected:
            sys.exit("v1 literal and v1 table code disagree on " + case["name"])
        out.append(dict(case, harness=case.get("harness", "mock"), children=runs_of(case["children"]),
                        expected=expected, v2_drivable=True))
    for case in CATALOG_CASES:
        # v1 resolves these parents by harness (muse, antigravity) from the catalog; the v2 test drives children
        # through Mock protocol lines, so these stay fixture-only until a vendor-line form is written for them.
        out.append(dict(case, children=runs_of(case["children"]), v2_drivable=False))
    json.dump({"v1": V1, "command": "/agents", "cases": out}, sys.stdout, ensure_ascii=False, indent=1)
    sys.stdout.write("\n")


main()
