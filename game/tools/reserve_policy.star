"""Game Layer S4: slot cap, exclusive profiling, wait/lease bounds, and in-memory ledger state transitions."""

def _next_lease_token(ledger):
    for n in range(1, len(ledger) + 2):
        cand = "lease-" + str(n)
        if cand not in ledger:
            return cand
    return "lease-" + str(len(ledger) + 1)

def decide_reserve(req, ledger, capacity = 8, is_child = False):
    if type(req) != "dict" or type(ledger) != "dict":
        return {"ok": False, "reason": "invalid reserve request or ledger"}
    if type(capacity) != "int" or capacity < 1 or capacity > 1024:
        return {"ok": False, "reason": "capacity must be 1..1024"}

    action = req.get("action", "acquire")
    raw_slots = req.get("slots", 1)
    raw_exclusive = req.get("exclusive", False)
    raw_mins = req.get("minutes", 30)
    raw_wait = req.get("waitSeconds", 0)
    lease_id = req.get("lease", "")

    if type(action) != "string" or type(lease_id) != "string":
        return {"ok": False, "reason": "invalid action or lease type"}
    if type(raw_exclusive) != "bool":
        return {"ok": False, "reason": "exclusive must be boolean"}
    exclusive = raw_exclusive
    if type(raw_slots) != "int" or type(raw_mins) != "int" or type(raw_wait) != "int":
        return {"ok": False, "reason": "slots, minutes, and waitSeconds must be integers"}

    slots = raw_slots
    minutes = raw_mins
    wait_s = raw_wait

    if wait_s < 0 or wait_s > 600:
        return {"ok": False, "reason": "waitSeconds must be 0..600"}
    if action == "release":
        if not lease_id or lease_id not in ledger:
            return {"ok": False, "reason": "unknown lease '" + lease_id + "'"}
        new_l = dict(ledger)
        new_l.pop(lease_id)
        return {"ok": True, "action": "release", "ledger": new_l}
    if action != "acquire" and action != "renew":
        return {"ok": False, "reason": "unknown reserve action '" + action + "'"}
    if action == "renew" and (not lease_id or lease_id not in ledger):
        return {"ok": False, "reason": "unknown lease '" + lease_id + "'"}

    if slots < 1 or slots > capacity:
        return {"ok": False, "reason": "slots must be 1.." + str(capacity)}
    if minutes < 1 or minutes > 180:
        return {"ok": False, "reason": "minutes must be 1..180"}
    if is_child and (exclusive or slots > 2):
        return {"ok": False, "reason": "child subagents capped at 2 slots and never exclusive"}

    used = 0
    for lid, item in ledger.items():
        if action == "renew" and lid == lease_id:
            continue
        used += capacity if item["exclusive"] else max(1, item["slots"])

    need = capacity if exclusive else slots
    if used + need > capacity:
        return {"ok": False, "code": 75, "reason": "no slot: want " + str(need) + " of " + str(capacity) + ", " + str(max(0, capacity - used)) + " free"}

    token = lease_id if action == "renew" else _next_lease_token(ledger)
    new_l = dict(ledger)
    new_l[token] = {"lease": token, "slots": need, "exclusive": exclusive, "minutes": minutes}
    return {"ok": True, "lease": new_l[token], "ledger": new_l}

def test_reserve_policy_tool():
    l = {}
    r1 = decide_reserve({"action": "acquire", "slots": 3, "minutes": 30}, l, 8, False)
    if not r1["ok"]:
        fail("acquire 3/8 failed")
    l = r1["ledger"]
    r_ex = decide_reserve({"action": "acquire", "exclusive": True, "minutes": 30}, l, 8, False)
    if r_ex["ok"] or r_ex.get("code") != 75:
        fail("exclusive must fail with tempfail 75 while slots held")
    r_ch = decide_reserve({"action": "acquire", "slots": 3, "minutes": 10}, l, 8, True)
    if r_ch["ok"]:
        fail("child >2 slots must refuse")
    # Regression: renew unknown lease must refuse; releasing lease-1 then acquiring new lease must not overwrite lease-2!
    if decide_reserve({"action": "renew", "lease": "lease-missing", "slots": 1, "minutes": 10}, l, 8, False)["ok"]:
        fail("renew with unknown lease must refuse")
    if decide_reserve({"action": "acquire", "slots": True, "minutes": 10}, l, 8, False)["ok"]:
        fail("bool slots must refuse cleanly")
    r2 = decide_reserve({"action": "acquire", "slots": 2, "minutes": 30}, l, 8, False)
    if not r2["ok"] or r2["lease"]["lease"] != "lease-2":
        fail("second acquire should produce lease-2")
    l2 = decide_reserve({"action": "release", "lease": "lease-1"}, r2["ledger"], 8, False)["ledger"]
    r3 = decide_reserve({"action": "acquire", "slots": 2, "minutes": 30}, l2, 8, False)
    if not r3["ok"] or r3["lease"]["lease"] == "lease-2" or "lease-2" not in r3["ledger"] or len(r3["ledger"]) != 2:
        fail("acquire after release must never collide with or overwrite lease-2")

    r_rel = decide_reserve({"action": "release", "lease": r1["lease"]["lease"]}, l, 8, False)
    r_ex2 = decide_reserve({"action": "acquire", "exclusive": True, "minutes": 30}, r_rel["ledger"], 8, False)
    if not r_ex2["ok"] or r_ex2["lease"]["slots"] != 8:
        fail("exclusive after release must take full capacity")
    if decide_reserve({"action": "acquire", "slots": 1, "exclusive": "false", "minutes": 10}, {}, 8, False)["ok"]:
        fail("string exclusive flag must refuse cleanly")
