#!/usr/bin/env python3
"""Writes grok_tools_line.json: v1's Grok startup tools line (GROK_TOOLS_LINE), read by AST from v1's own driver.py,
never typed. Release v1.0.80 (6f6b54693), drivers/rpc/nexus_rpc/driver.py:38-42; the driver adds it to a Grok AI's
instructions when it is served the project tools (driver.py:1784).

Usage: git show v1.0.80:drivers/rpc/nexus_rpc/driver.py > /tmp/driver.py
       python3 -I gen_grok_tools_line.py /tmp/driver.py <this directory>

must_contain names the sentences of the line this row is about (PR #1010: a tool nexus does not serve is refused, the
refusal can end the turn, and sub-agents must be told). Each must be in v1's line, or nothing is written.
"""
import ast
import json
import sys
from pathlib import Path

MUST_CONTAIN = [
    "Only use_tool with listed names.",
    "A refused call can cancel all children. Tell workers too.",
]

driver, out = Path(sys.argv[1]).read_text(encoding="utf-8"), Path(sys.argv[2])
line = None
for node in ast.parse(driver).body:
    if (isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name)
            and node.targets[0].id == "GROK_TOOLS_LINE"):
        line = ast.literal_eval(node.value)
if not isinstance(line, str):
    sys.exit("gen_grok_tools_line: no GROK_TOOLS_LINE string in " + sys.argv[1])
missing = [s for s in MUST_CONTAIN if s not in line]
if missing:
    sys.exit("gen_grok_tools_line: v1's line does not say: " + " | ".join(missing))
doc = {"harness": "grok", "include_project_tools": True, "line": line, "must_contain": MUST_CONTAIN}
(out / "grok_tools_line.json").write_text(json.dumps(doc, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
