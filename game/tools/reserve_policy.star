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
    if action == "renew" and (not lease_id or lease_id not in ledger):
        return {"ok": False, "reason": "unknown lease '" + lease_id + "'"}

    if slots < 1 or slots > capacity:
        return {"ok": False, "reason": "slots must be 1.." + str(capacity)}
    if minutes < 1 or minutes > 180:
        return {"ok": False, "reason": "minutes must be 1..180"}
    if is_child and (exclusive or slots > 2):
        return {"ok": False, "reason": "child subagents capped at 2 slots and never exclusive"}

    used = 0
    max_seq = 0
    for lid, item in ledger.items():
        seq = int(item.get("seq", 0))
        if seq > max_seq:
            max_seq = seq
        if lid.startswith("lease-") and lid[6:].isdigit():
            n = int(lid[6:])
            if n > max_seq:
                max_seq = n
        if action == "renew" and lid == lease_id:
            continue
        used += capacity if item["exclusive"] else max(1, item["slots"])

    need = capacity if exclusive else slots
    if used + need > capacity:
        return {"ok": False, "code": 75, "reason": "no slot: want " + str(need) + " of " + str(capacity) + ", " + str(capacity - used) + " free"}

    if action == "renew":
        token = lease_id
        seq_val = int(ledger[lease_id].get("seq", max_seq))
    else:
        seq_val = max_seq + 1
        token = "lease-" + str(seq_val)
    new_l = dict(ledger)
    new_l[token] = {"lease": token, "seq": seq_val, "slots": need, "exclusive": exclusive, "minutes": minutes}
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
    r_rel = decide_reserve({"action": "release", "lease": r1["lease"]["lease"]}, l, 8, False)
    r_ex2 = decide_reserve({"action": "acquire", "exclusive": True, "minutes": 30}, r_rel["ledger"], 8, False)
    if not r_ex2["ok"] or r_ex2["lease"]["slots"] != 8:
        fail("exclusive after release must take full capacity")

    # game.md L6: releasing lease-1 while lease-2 is active must NOT reuse lease-2!
    la = decide_reserve({"action": "acquire", "slots": 1, "minutes": 10}, {}, 8, False)
    lb = decide_reserve({"action": "acquire", "slots": 1, "minutes": 10}, la["ledger"], 8, False)
    l_rel = decide_reserve({"action": "release", "lease": la["lease"]["lease"]}, lb["ledger"], 8, False)
    lc = decide_reserve({"action": "acquire", "slots": 1, "minutes": 10}, l_rel["ledger"], 8, False)
    if not lc["ok"] or lc["lease"]["lease"] == lb["lease"]["lease"] or len(lc["ledger"]) != 2:
        fail("acquire after releasing earlier lease must never collide with or overwrite active lease")

    # renew on unknown lease must fail closed
    r_unk = decide_reserve({"action": "renew", "lease": "lease-999", "slots": 1, "minutes": 10}, lc["ledger"], 8, False)
    if r_unk["ok"]:
        fail("renew on unknown lease must be refused")
