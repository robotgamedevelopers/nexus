#!/usr/bin/env python3
"""v1 parity fixture, driver layer, for nexus_rough_edge (card rough-edge).

In v1 an AI's nexus_rough_edge call is checked by its driver before anything reaches the server
(drivers/claude/src/house.ts houseFields, drivers/rpc/nexus_rpc/house_tool.py house_fields, the same checks and
words): a refusal is answered at once, isError true, and nothing is recorded. This runs v1's own RPC driver code
(release v1.0.80) on each case and writes driver.jsonl; it also writes tool.json, v1's tools/list entry for the tool.

    git archive v1.0.80 drivers/rpc/nexus_rpc | tar -x -C "$TMP"
    python3 -I gen_v1_driver_cases.py "$TMP/drivers/rpc" .

Each case: {"id", "cites", "args", "text", "is_error": true}. Invented example data only.
"""
import json
import sys
from pathlib import Path

rpc_dir, out_dir = Path(sys.argv[1]), Path(sys.argv[2])
sys.path.insert(0, str(rpc_dir))
from nexus_rpc import house_tool, served  # noqa: E402  (v1's own code, v1.0.80)

DID, HAPPENED, EXPECTED = "Ran nexus_widget list with no arguments", "It printed every widget twice", "Each widget once"
FULL = {"did": DID, "happened": HAPPENED, "expected": EXPECTED}

CASES = [
    ("unknown-field", "house.ts:352-354", {**FULL, "severity": "high"}),
    ("unknown-field-before-action", "house.ts:352-354 (fields are checked first)", {"action": "delete", "x": 1}),
    ("unknown-field-on-mine", "house.ts:352-354", {"action": "mine", "round": "2026-12-01"}),
    ("unknown-action", "house.ts:357", {"action": "delete", **FULL}),
    ("unknown-action-case", "house.ts:357 (actions are exact)", {"action": "Mine"}),
    ("unknown-action-empty", "house.ts:357", {"action": ""}),
    ("unknown-action-number", "house.ts:287-289, 357", {"action": 5}),
    ("report-no-fields", "house.ts:358 (report is the default action)", {}),
    ("report-missing-expected", "house.ts:358", {"did": DID, "happened": HAPPENED}),
    ("report-missing-did-explicit", "house.ts:358", {"action": "report", "happened": HAPPENED, "expected": EXPECTED}),
    ("report-did-not-text", "house.ts:335-341 (text)", {"did": 7, "happened": HAPPENED, "expected": EXPECTED}),
    ("report-expected-null", "house.ts:335-341", {"did": DID, "happened": HAPPENED, "expected": None}),
    ("report-did-past-limit", "house.ts:46 (kStoryMax 4096 bytes), 335-341", {"did": "d" * 4097, "happened": HAPPENED, "expected": EXPECTED}),
    ("report-happened-past-limit-bytes", "house.ts:338 (bytes, not characters)", {"did": DID, "happened": "é" * 2049, "expected": EXPECTED}),
    ("report-checks-did-before-happened", "house.ts:361-362 (did, happened, expected in order)", {"did": 1, "happened": 2, "expected": 3}),
    ("report-how-often-unknown", "house.ts:363-368, 49 (kOften)", {**FULL, "how_often": "weekly"}),
    ("report-how-often-case", "house.ts:363-368", {**FULL, "how_often": "Once"}),
    ("report-how-often-not-text", "house.ts:363-368", {**FULL, "how_often": 3}),
]


def answer(args):
    try:
        house_tool.house_fields(house_tool.EDGE, args)
    except house_tool.Refused as why:
        return str(why)
    raise SystemExit(f"not refused by the driver: {args!r}")


with open(out_dir / "driver.jsonl", "w", encoding="utf-8") as f:
    for cid, cites, args in CASES:
        f.write(json.dumps({"id": cid, "cites": "drivers/claude/src/house.ts and drivers/rpc/nexus_rpc/house_tool.py: " + cites,
                            "args": args, "text": answer(args), "is_error": True}, ensure_ascii=False) + "\n")

(out_dir / "tool.json").write_text(json.dumps(served.tool(house_tool.EDGE), indent=1, ensure_ascii=False) + "\n", encoding="utf-8")
