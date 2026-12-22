#!/usr/bin/env python3
"""Writes expected.json from v1's own helper: python3 -I gen_expected.py <nexus-cairn built from release v1.0.80>.

Each call goes to the helper as v1's drivers send it (drivers/rpc/nexus_rpc/tool_helper.py call, and
drivers/claude/src/tool-helper.ts callHelperWith): the arguments as compact JSON on stdin, argv
`mcp-call <store> [<session> <previous>]`, an empty environment; the answer is stdout when it exits 0, else its
stderr stripped, with isError set. Store paths in an answer are written as <store> and <previous>.
"""
import json
import os
import subprocess
import sys
import tempfile

here = os.path.dirname(os.path.abspath(__file__))


def expand(v):
    if isinstance(v, dict):
        if set(v) == {"$repeat"}:
            s, n = v["$repeat"]
            return s * n
        return {k: expand(x) for k, x in v.items()}
    if isinstance(v, list):
        return [expand(x) for x in v]
    return v


def main():
    helper = os.path.abspath(sys.argv[1])
    cases = json.load(open(os.path.join(here, "cases.json"), encoding="utf-8"))
    out = {"tool": cases["tool"], "source": cases["source"], "helper": "nexus-cairn mcp-call", "scenarios": []}
    for sc in cases["scenarios"]:
        with tempfile.TemporaryDirectory() as tmp:
            state = os.path.join(tmp, "state", "cairn")
            os.makedirs(state)
            per_session = os.path.join(state, str(sc["session_id"]))
            own = os.path.join(tmp, "home", "cairns")
            os.makedirs(own)
            results = []
            for c in sc["calls"]:
                if sc["mode"] == "session" or c.get("store") == "previous":
                    argv = [helper, "mcp-call", per_session]
                elif sc.get("previous"):
                    argv = [helper, "mcp-call", own, f"nexus-{sc['session_id']}", per_session]
                else:
                    argv = [helper, "mcp-call", own, f"nexus-{sc['session_id']}"]
                body = json.dumps(expand(c["args"]), ensure_ascii=False, separators=(",", ":")).encode()
                p = subprocess.run(argv, input=body, env={"TMPDIR": tmp}, capture_output=True, timeout=60)
                text = p.stderr.decode().strip() if p.returncode else p.stdout.decode()
                for path, name in ((own, "<store>"), (per_session, "<previous>" if sc["mode"] == "own" else "<store>"), (tmp, "<tmp>")):
                    text = text.replace(path, name)
                results.append({"name": c["name"], "isError": bool(p.returncode), "exit": p.returncode, "text": text})
            out["scenarios"].append({"name": sc["name"], "results": results})
    with open(os.path.join(here, "expected.json"), "w", encoding="utf-8") as f:
        json.dump(out, f, ensure_ascii=False, indent=1)
        f.write("\n")


main()
