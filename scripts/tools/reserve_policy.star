"""Game Layer S4: slot cap, exclusive profiling, wait/lease bounds, and in-memory ledger state transitions."""

def decide_reserve(req, ledger, capacity = 8, is_child = False):
    action = req.get("action", "acquire")
    slots = int(req.get("slots", 1))
    exclusive = bool(req.get("exclusive", False))
    minutes = int(req.get("minutes", 30))
    wait_s = int(req.get("waitSeconds", 0))
    lease_id = req.get("lease", "")

    if wait_s < 0 or wait_s > 600:
        return {"ok": False, "reason": "waitSeconds must be 0..600"}
    if action == "release":
        if lease_id not in ledger:
            return {"ok": False, "reason": "unknown lease '" + lease_id + "'"}
        new_l = dict(ledger)
        new_l.pop(lease_id)
        return {"ok": True, "action": "release", "ledger": new_l}
    if action != "acquire" and action != "renew":
        return {"ok": False, "reason": "unknown reserve action '" + action + "'"}

    if slots < 1 or slots > capacity:
        return {"ok": False, "reason": "slots must be 1.." + str(capacity)}
    if minutes < 1 or minutes > 180:
        return {"ok": False, "reason": "minutes must be 1..180"}
    if is_child and exclusive:
        return {"ok": False, "reason": "child subagents never take exclusive leases"}

    used = 0
    for lid, item in ledger.items():
        if action == "renew" and lid == lease_id:
            continue
        used += capacity if item["exclusive"] else max(1, item["slots"])

    need = capacity if exclusive else slots
    if used + need > capacity:
        return {"ok": False, "code": 75, "reason": "no slot: want " + str(need) + " of " + str(capacity) + ", " + str(capacity - used) + " free"}

    token = lease_id if action == "renew" and lease_id in ledger else ("lease-" + str(len(ledger) + 1))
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
    # Row 3.9: no per-child slot count; a child takes what is free, as any AI does (v1 tools/reserve has no child rule).
    r_ch = decide_reserve({"action": "acquire", "slots": 5, "minutes": 10}, l, 8, True)
    if not r_ch["ok"] or r_ch["lease"]["slots"] != 5:
        fail("child must take 5 free slots, past the old 2")
    r_ch_ex = decide_reserve({"action": "acquire", "exclusive": True, "minutes": 10}, {}, 8, True)
    if r_ch_ex["ok"]:
        fail("child exclusive must refuse")
    r_rel = decide_reserve({"action": "release", "lease": r1["lease"]["lease"]}, l, 8, False)
    r_ex2 = decide_reserve({"action": "acquire", "exclusive": True, "minutes": 30}, r_rel["ledger"], 8, False)
    if not r_ex2["ok"] or r_ex2["lease"]["slots"] != 8:
        fail("exclusive after release must take full capacity")
