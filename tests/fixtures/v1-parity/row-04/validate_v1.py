"""Replays tests/fixtures/v1-parity/row-04/cases.json through v1's own driver code (v1.0.80, drivers/rpc; first run at main 01058c7a),
the way drivers/rpc/test_throttle.py:test_provider_limits does, and checks each case's expected outcome."""
import json, sys
from contextlib import nullcontext
from types import SimpleNamespace
from unittest.mock import AsyncMock, Mock, patch
sys.path.insert(0, sys.argv[1])
from nexus_rpc import backends, driver

doc = json.load(open(sys.argv[2]))
bad = 0
for case in doc["cases"]:
    harness = case["harness"]
    msgs = []
    for line in case["lines"]:
        m = {k: v for k, v in line.items() if k != "jsonrpc"}
        if "id" in m: m["id"] = 1
        msgs.append(m)
    rpc = driver.Rpc(None)
    rpc.write = AsyncMock()
    rpc.read = AsyncMock(side_effect=msgs)
    turn = SimpleNamespace(sid=doc["provider_session"], harness=harness, agents=Mock(), caps={}, adopt=None, wake=False,
                           model="", session_model="", effort="", session_effort="", prompt="hello",
                           args=SimpleNamespace(cwd="."), current_meter=Mock(), emit_meter=Mock(),
                           steered_end=AsyncMock(), steering=AsyncMock(), child_agents=Mock(), delta=Mock(),
                           clear_parent_tools=Mock(), block=Mock(), tokens=Mock(), goal=Mock())

    async def prompt():
        if harness in ("grok", "antigravity"):
            await backends.acp_prompt(rpc, turn)
        else:
            reply = await rpc.call("turn/start", {}, quota_provider=harness)
            if harness == "muse":
                await backends.muse_turn(rpc, turn, reply["turnId"], steer=False)

    got, cause = "ok", None
    with patch.object(driver.asyncio, "timeout", return_value=nullcontext()):
        try:
            prompt().send(None)
            got = "pending"
        except StopIteration:
            got = "ok"
        except backends.Failure as f:
            got, cause = f.code, str(f)
        except Exception as e:
            got, cause = "exception", repr(e)
    reply = "".join(c.args[0] for c in turn.delta.call_args_list)
    exp = case["expect"]
    ok = got == exp["code"]
    if ok and "cause" in exp: ok = cause == exp["cause"]
    if ok and "reply" in exp: ok = reply == exp["reply"]
    bad += not ok
    print(("PASS" if ok else "FAIL"), case["name"], "->", got, repr(cause), repr(reply))
print(f"{len(doc['cases']) - bad}/{len(doc['cases'])} cases match v1")
sys.exit(1 if bad else 0)
