#!/usr/bin/env python3
"""Positive control for test_cairn_v1_parity.py: v1's nexus_cairn behind v2's broker-host command line.

Takes nexus_broker_host's arguments (--ai, --owner, --session, --stdio, ...) and answers newline-delimited JSON-RPC
(initialize, tools/list, tools/call nexus_cairn) by running v1's helper the way v1's drivers did
(drivers/rpc/nexus_rpc/tool_helper.py call): `<helper> mcp-call <store>` with the arguments as compact JSON on stdin,
stdout on exit 0, stripped stderr with isError otherwise. The store is $HOME/cairn/<session>, nexus's per-session store
(src/server/drivers.cpp:2860-2862). The helper is <--nova-bin-dir>/nexus-cairn: built from main 01058c7a5's tools/cairn
(CMakeLists.txt:884-892). Use it as the test's --broker, with --nova-bin-dir, to check the test itself: every driven
call passes.
"""
import json
import os
import subprocess
import sys


def main():
    args = sys.argv[1:]
    session = args[args.index("--session") + 1] if "--session" in args else ""
    helper = os.path.join(args[args.index("--nova-bin-dir") + 1], "nexus-cairn") if "--nova-bin-dir" in args else ""
    store = os.path.join(os.environ.get("HOME", "/nonexistent"), "cairn", session)
    os.makedirs(os.path.dirname(store), exist_ok=True)
    for line in sys.stdin:
        if not line.strip():
            continue
        req = json.loads(line)
        rid, method = req.get("id"), req.get("method")
        if method == "initialize":
            res = {"protocolVersion": "2024-11-05", "capabilities": {"tools": {}}, "serverInfo": {"name": "v1-ref"}}
        elif method == "tools/list":
            res = {"tools": [{"name": "nexus_cairn", "inputSchema": {"type": "object"}}]}
        elif method == "tools/call" and req["params"].get("name") == "nexus_cairn":
            body = json.dumps(req["params"].get("arguments", {}), ensure_ascii=False, separators=(",", ":")).encode()
            p = subprocess.run([helper, "mcp-call", store], input=body, capture_output=True,
                               env={"TMPDIR": os.environ.get("TMPDIR", "/tmp")})
            text = p.stderr.decode().strip() if p.returncode else p.stdout.decode()
            res = {"content": [{"type": "text", "text": text}], "isError": bool(p.returncode)}
        else:
            print(json.dumps({"jsonrpc": "2.0", "id": rid, "error": {"code": -32601, "message": "not found"}}),
                  flush=True)
            continue
        print(json.dumps({"jsonrpc": "2.0", "id": rid, "result": res}, ensure_ascii=False), flush=True)


main()
