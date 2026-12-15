"""Writes cases.json (stdout) for PORTS row 4: v1 #1745's throttle cases as vendor stdout lines. python3 -I gen_cases.py > cases.json"""
import json, sys
SID = "provider-session"
def err(e): return {"jsonrpc": "2.0", "id": 3, "error": e}
def res(r): return {"jsonrpc": "2.0", "id": 3, "result": r}
def note(m, p): return {"jsonrpc": "2.0", "method": m, "params": p}
def rej(data, code=-32000, msg="Request rejected"):
    e = {"code": code, "message": msg}
    if data is not None: e["data"] = data
    return e
def retry(status, sid=SID, tid="t"):
    return note("turn/retryScheduled", {"sessionId": sid, "turnId": tid, "nextAttempt": 2, "maxAttempts": 2,
                "retryDelayMs": 1, "system": "synthetic", "errorKind": "opaque", "httpStatus": status})
MODEL = {"kind": "modelError", "message": "Request rejected", "retryable": False, "quota": None}
def muse_done(error=MODEL, terminal="failed"):
    p = {"sessionId": SID, "turnId": "t", "terminal": terminal}
    if error is not None: p["error"] = error
    return note("turn/completed", p)
def item(method, tid="t"):
    return note(method, {"sessionId": SID, "item": {"itemId": "i", "turnId": tid, "kind": "agentMessage", "text": "partial"}})
def chunk(text):
    return note("session/update", {"sessionId": SID, "update": {"sessionUpdate": "agent_message_chunk",
                "content": {"type": "text", "text": text}}})
CAUSE = "The {} provider reported a rate limit or overload."
cases = []
def case(name, harness, lines, code, source, reply=None):
    c = {"name": name, "harness": harness, "lines": lines, "expect": {"code": code}, "source": source}
    if code == "rate-limit":
        c["expect"]["cause"] = CAUSE.format(harness)
        c["expect"]["reply"] = ""
    if reply is not None: c["expect"]["reply"] = reply
    cases.append(c)

T = "drivers/rpc/fixtures/throttle.json + test_throttle.py:23 (test_provider_limits)"
# --- the 13 cases of v1's throttle.json, as vendor stdout lines ---
case("Codex overloaded", "codex", [err(rej({"codexErrorInfo": "serverOverloaded"}))], "rate-limit", T)
for k in ("global_rate_limit", "concurrency_limit", "rate_limited", "service_unavailable"):
    case("Grok " + k, "grok", [err(rej({"kind": k}))], "rate-limit", T)
case("Grok prompt completion", "grok", [note("_x.ai/session/prompt_complete", {"sessionId": SID, "errorKind": "rate_limited"}),
     res({"stopReason": "cancelled"})], "rate-limit", T)
case("Grok prompt result", "grok", [res({"stopReason": "cancelled", "_meta": {"errorKind": "rate_limited"}})], "rate-limit", T)
for s in (429, 503, 529):
    case(f"Muse terminal model error after HTTP {s}", "muse", [res({"turnId": "t"}), retry(s), muse_done()], "rate-limit", T)
case("Antigravity rpc error: code = ResourceExhausted desc = too many requests", "antigravity",
     [err(rej(None, msg="rpc error: code = ResourceExhausted desc = too many requests"))], "rate-limit", T)
case("Antigravity 503 MODEL_CAPACITY_EXHAUSTED", "antigravity", [err(rej(None, msg="503 MODEL_CAPACITY_EXHAUSTED"))], "rate-limit", T)
case("Antigravity RATE_LIMIT_EXCEEDED", "antigravity", [err(rej(None, msg="RATE_LIMIT_EXCEEDED"))], "rate-limit", T)
case("Antigravity executor", "antigravity", [chunk("agent executor error: rpc error: code = Resource"),
     chunk("Exhausted desc = too many requests"), res({"stopReason": "end_turn"})], "rate-limit", T)

# --- test_provider_fields_and_http_statuses (test_throttle.py:54) ---
F = "test_throttle.py:54 (test_provider_fields_and_http_statuses); backends.py:134 turn_throttle"
for s in (429, 503, 529):
    case(f"Codex httpStatusCode {s}", "codex", [err(rej({"codexErrorInfo": {"httpConnectionFailed": {"httpStatusCode": s}}}))], "rate-limit", F)
case("Codex rateLimitExceeded", "codex", [err(rej({"codexErrorInfo": "rateLimitExceeded"}))], "rate-limit", F)
case("Grok kind overloaded is not a throttle", "grok", [err(rej({"kind": "overloaded"}))], "harness", F)
case("Muse turn/start data.kind overloaded is the local server, not a throttle", "muse", [err(rej({"kind": "overloaded"}))], "harness", F)
for k in ("api", "serialization", "idle_timeout", "max_tokens_truncation"):
    case(f"Grok completion errorKind {k} is not a throttle", "grok",
         [note("_x.ai/session/prompt_complete", {"sessionId": SID, "errorKind": k}), res({"stopReason": "end_turn"})], "ok", F)
case("Antigravity RESOURCE_EXHAUSTED_OTHER is not a throttle", "antigravity", [err(rej(None, msg="RESOURCE_EXHAUSTED_OTHER"))], "harness", F)
case("Antigravity code -32603 data RESOURCE_EXHAUSTED", "antigravity", [err({"code": -32603, "message": "Internal error", "data": "RESOURCE_EXHAUSTED"})], "rate-limit", F)

# --- per-model quota and quota reasons (test_throttle.py:66, :73) ---
Q = "test_throttle.py:66 / :73; backends.py:120 antigravity_throttle, :160 turn_quota"
pm = "RESOURCE_EXHAUSTED: You have exhausted your quota on this model."
case("Antigravity per-model quota is neither throttle nor account limit", "antigravity",
     [err(rej({"reason": "QUOTA_EXHAUSTED"}, msg=pm))], "harness", Q)
case("Antigravity per-model quota said only in the message", "antigravity", [err(rej(None, msg=pm))], "harness", Q)
for r in ("GEMINI_ENTERPRISE_USER_QUOTA_EXHAUSTED", "STOP_REASON_QUOTA_EXHAUSTED"):
    case(f"Antigravity reason {r} overrides RESOURCE_EXHAUSTED", "antigravity", [err(rej({"reason": r}, msg="RESOURCE_EXHAUSTED"))], "harness", Q)
    case(f"Antigravity gateway text with {r}", "antigravity",
         [err(rej(None, msg="rpc error: code = ResourceExhausted desc = " + r))], "harness", Q)

# --- reply text is never a limit (test_throttle.py:81) ---
txt = "RESOURCE_EXHAUSTED is a possible status."
case("Antigravity reply naming a gateway status is reply text", "antigravity", [chunk(txt), res({"stopReason": "end_turn"})], "ok",
     "test_throttle.py:81 (test_mention_of_gateway_status_is_normal_reply_text)", reply=txt)

# --- Muse: only the latest retry of this session and turn (test_throttle.py:90) ---
M = "test_throttle.py:90 (test_muse_uses_only_the_latest_retry_of_this_turn); backends.py:2739 muse_turn"
case("Muse modelError with no retry", "muse", [res({"turnId": "t"}), muse_done()], "harness", M)
case("Muse later retry without a status replaces 429", "muse", [res({"turnId": "t"}), retry(429), retry(None), muse_done()], "harness", M)
case("Muse retries of another session or turn do not count", "muse",
     [res({"turnId": "t"}), retry(429, sid="other-session"), retry(503, tid="other-turn"), muse_done()], "harness", M)
case("Muse last retry 500 after 503", "muse", [res({"turnId": "t"}), retry(503), retry(500), muse_done()], "harness", M)
case("Muse last retry of this turn is 429", "muse",
     [res({"turnId": "t"}), retry(500), retry(429), retry(500, tid="other-turn"), muse_done()], "rate-limit", M)
case("Muse tierLimit quota is a usage limit, not a throttle", "muse",
     [res({"turnId": "t"}), retry(529), muse_done({**MODEL, "quota": {"limitKind": "tierLimit"}})], "usage-limit", M)

# --- Muse: progress clears the retry status (test_throttle.py:130-163) ---
P = "test_throttle.py:130-163 (muse_progress cases); backends.py:2749-2798"
ctx = {**MODEL, "message": "400 context too long"}
tok = note("session/tokenUsage", {"sessionId": SID, "turnId": "t", "promptTokens": 10})
case("Muse item/started clears the retry", "muse", [res({"turnId": "t"}), retry(429), item("item/started"), muse_done(ctx)], "harness", P)
case("Muse item/delta of an open item clears the retry", "muse",
     [res({"turnId": "t"}), item("item/started"), retry(429),
      note("item/delta", {"sessionId": SID, "itemId": "i", "field": "text", "delta": "ok"}), muse_done(ctx)], "harness", P)
case("Muse item/completed clears the retry", "muse", [res({"turnId": "t"}), retry(429), item("item/completed"), muse_done(ctx)], "harness", P)
case("Muse token usage clears the retry", "muse", [res({"turnId": "t"}), retry(429), tok, muse_done(ctx)], "harness", P)
case("Muse context too long after a successful step", "muse",
     [res({"turnId": "t"}), retry(429), item("item/completed"), tok, muse_done(ctx)], "harness", P)
case("Muse unrelated progress does not clear the retry", "muse",
     [res({"turnId": "t"}), retry(429), item("item/started", "other-turn"),
      note("item/delta", {"sessionId": SID, "itemId": "i", "field": "text", "delta": "ok"}),
      item("item/completed", "other-turn"), note("session/tokenUsage", {"sessionId": "other-session", "turnId": "t"}), muse_done()],
     "rate-limit", P)
case("Muse vendor retry can succeed", "muse", [res({"turnId": "t"}), retry(503), muse_done(None, "completed")], "ok",
     "test_throttle.py:156 (test_muse_vendor_retry_can_succeed)")

# --- Grok: only the current session's completion refusal (test_throttle.py:166) ---
G = "test_throttle.py:166 (test_grok_only_the_current_provider_refusal); backends.py:108, :2424"
case("Grok rate_limited completion of another session is ignored", "grok",
     [note("_x.ai/session/prompt_complete", {"sessionId": "other-session", "errorKind": "rate_limited"}),
      note("_x.ai/session/prompt_complete", {"sessionId": SID, "errorKind": "api", "message": "rate_limited"}),
      res({"stopReason": "end_turn"})], "ok", G)
case("Grok usage_limit_reached completion is a usage limit", "grok",
     [note("_x.ai/session/prompt_complete", {"sessionId": SID, "errorKind": "usage_limit_reached"}),
      res({"stopReason": "end_turn"})], "usage-limit", G)

json.dump({"provider_session": SID, "prompt_request_id": 3, "cases": cases}, sys.stdout, indent=1)
print()
