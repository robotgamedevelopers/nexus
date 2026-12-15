#!/usr/bin/env python3
"""Regenerates this fixture from v1 (main 01058c7a) without importing it.

Usage: git show 01058c7a:drivers/rpc/nexus_rpc/muse_account.py > /tmp/m.py
       git show 01058c7a:drivers/rpc/nexus_rpc/backends.py > /tmp/b.py
       python3 -I generate.py /tmp/m.py /tmp/b.py <out-dir>

Reads the literals SUBAGENT_AGENTS and CHILD_TOOLS_NOTE and the pure functions _agent_definition,
subagent_instructions (muse_account.py) and MuseAgents._resolve_run (backends.py) by AST, and evaluates only those.
"""
import ast
import json
import sys
from pathlib import Path


def pick(tree, names):
    out = {}
    for node in ast.walk(tree):
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            if node.targets[0].id in names:
                out[node.targets[0].id] = node
        elif isinstance(node, ast.FunctionDef) and node.name in names:
            out[node.name] = node
    return out


muse_src, back_src, out = Path(sys.argv[1]).read_text(), Path(sys.argv[2]).read_text(), Path(sys.argv[3])
m = pick(ast.parse(muse_src), {"SUBAGENT_AGENTS", "CHILD_TOOLS_NOTE", "_agent_definition", "subagent_instructions"})
ns = {"SUBAGENT_AGENTS": ast.literal_eval(m["SUBAGENT_AGENTS"].value),
      "CHILD_TOOLS_NOTE": ast.literal_eval(m["CHILD_TOOLS_NOTE"].value)}
for fn in ("_agent_definition", "subagent_instructions"):
    exec(compile(ast.Module([m[fn]], []), fn, "exec"), ns)
b = pick(ast.parse(back_src), {"_resolve_run"})
exec(compile(ast.Module([b["_resolve_run"]], []), "_resolve_run", "exec"), ns)

agents = ns["SUBAGENT_AGENTS"]
roles = {name: (model, effort) for name, model, effort, _ in agents}

(out / "role_defaults.tsv").write_text(
    "role\tmodel\teffort\tdescription\n" + "".join(f"{n}\t{mo}\t{e}\t{d}\n" for n, mo, e, d in agents))
(out / "room").mkdir(exist_ok=True)
for n, mo, e, d in agents:
    (out / "room" / f"{n}.md").write_text(ns["_agent_definition"](n, mo, e, d))
(out / "subagent_instructions.txt").write_text(ns["subagent_instructions"]())


class Agents:  # MuseAgents' state that _resolve_run reads
    def __init__(self, model, effort):
        self.parent_model, self.parent_effort, self.role_models = model, effort, roles


Agents._resolve_run = ns["_resolve_run"]
PARENT = ("muse-wonder-1.0", "high")  # parent at high, so a wonder child that inherited the parent would show high
cases = [
    ("wonder-by-agent-path", {"kind": "subagent", "itemId": "w1", "agentPath": "main/wonder/1"}),
    ("wonder-by-role", {"kind": "subagent", "itemId": "w2", "agentPath": "main/w/2", "role": "wonder"}),
    ("wonder-reports-own-model-only", {"kind": "subagent", "itemId": "w3", "agentPath": "main/wonder/3",
                                       "modelId": "muse-wonder-1.0"}),
    ("wonder-reports-effort", {"kind": "subagent", "itemId": "w4", "agentPath": "main/wonder/4",
                               "reasoningEffort": "high"}),
    ("wonder-reports-other-model", {"kind": "subagent", "itemId": "w5", "agentPath": "main/wonder/5",
                                    "modelId": "muse-spark-1.3"}),
    ("general-purpose-control", {"kind": "subagent", "itemId": "g1", "agentPath": "main/general-purpose/1"}),
    ("spark-control", {"kind": "subagent", "itemId": "s1", "agentPath": "main/spark/1"}),
    ("unknown-role-takes-parent", {"kind": "subagent", "itemId": "u1", "agentPath": "main/custom/1"}),
]
rows = ["case\tparent_model\tparent_effort\titem_json\tmodel\teffort\n"]
for name, item in cases:
    item = dict(item, status="inProgress")
    model, effort = Agents(*PARENT)._resolve_run(item)
    rows.append(f"{name}\t{PARENT[0]}\t{PARENT[1]}\t{json.dumps(item, separators=(',', ':'))}\t{model}\t{effort}\n")
(out / "child_runs.tsv").write_text("".join(rows))
