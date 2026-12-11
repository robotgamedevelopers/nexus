"""Game Layer S2: fleet play capability gates (fleet.run) and reservation policy hooks (reserve.set)."""

READ_VERBS = ["machines", "host", "tailnet", "rented", "status"]
WRITE_VERBS = ["deploy", "restart", "sync", "play", "update"]

def decide_fleet_play(context):
    if type(context) != "dict":
        return {"allowed": False, "reason": "FLEET REFUSED: invalid fleet request"}
    verb = context.get("verb", "")
    if type(verb) != "string":
        return {"allowed": False, "reason": "FLEET REFUSED: invalid fleet verb type"}
    is_admin = bool(context.get("is_admin", False))
    is_child = bool(context.get("is_child", False))

    if verb in READ_VERBS:
        return {"allowed": True, "capability": "fleet.read"}
    if verb in WRITE_VERBS:
        if not is_admin or is_child:
            return {"allowed": False, "reason": "FLEET REFUSED: '" + verb + "' requires non-child admin seat"}
        return {"allowed": True, "capability": "fleet.run"}
    return {"allowed": False, "reason": "FLEET REFUSED: unknown fleet verb '" + verb + "'"}

def decide_reserve_grant(context):
    if type(context) != "dict":
        return {"allowed": False, "reason": "RESERVE REFUSED: invalid reserve request"}
    raw_slots = context.get("slots", 1)
    raw_cap = context.get("capacity", 8)
    raw_mins = context.get("minutes", 30)
    if type(raw_slots) != "int" or type(raw_cap) != "int" or type(raw_mins) != "int":
        return {"allowed": False, "reason": "RESERVE REFUSED: slots, capacity, and minutes must be integers"}
    slots = raw_slots
    capacity = raw_cap
    exclusive = bool(context.get("exclusive", False))
    is_child = bool(context.get("is_child", False))
    minutes = raw_mins

    if capacity < 1 or capacity > 1024:
        return {"allowed": False, "reason": "RESERVE REFUSED: capacity must be 1..1024"}
    if slots < 1 or slots > capacity:
        return {"allowed": False, "reason": "RESERVE REFUSED: slots must be 1.." + str(capacity)}
    if minutes < 1 or minutes > 180:
        return {"allowed": False, "reason": "RESERVE REFUSED: lease minutes must be 1..180"}
    if is_child and exclusive:
        return {"allowed": False, "reason": "RESERVE REFUSED: child subagents cannot take exclusive host leases"}
    if is_child and slots > 2:
        return {"allowed": False, "reason": "RESERVE REFUSED: child subagents capped at 2 slots"}
    return {"allowed": True, "slots": capacity if exclusive else slots, "exclusive": exclusive, "minutes": minutes}

def test_fleet_hooks_policy():
    if not decide_fleet_play({"verb": "machines", "is_admin": False, "is_child": True})["allowed"]:
        fail("read fleet verb must allow child/non-admin")
    if decide_fleet_play({"verb": "deploy", "is_admin": False, "is_child": False})["allowed"]:
        fail("non-admin deploy must refuse")
    if decide_fleet_play({"verb": "deploy", "is_admin": True, "is_child": True})["allowed"]:
        fail("child admin deploy must refuse")
    if decide_fleet_play({"verb": 123})["allowed"]:
        fail("non-string fleet verb must refuse cleanly")
    if not decide_fleet_play({"verb": "deploy", "is_admin": True, "is_child": False})["allowed"]:
        fail("admin deploy should succeed")
    if decide_reserve_grant({"slots": 1, "capacity": 8, "exclusive": True, "is_child": True})["allowed"]:
        fail("child exclusive reserve must refuse")
    if decide_reserve_grant({"slots": 4, "capacity": 8, "exclusive": False, "is_child": True})["allowed"]:
        fail("child >2 slots must refuse")
    if decide_reserve_grant({"slots": True, "capacity": 8})["allowed"] or decide_reserve_grant({"slots": 1, "capacity": 0})["allowed"]:
        fail("bool slots or zero capacity must refuse cleanly")
    g = decide_reserve_grant({"slots": 2, "capacity": 8, "exclusive": True, "is_child": False, "minutes": 60})
    if not g["allowed"] or g["slots"] != 8:
        fail("admin exclusive reserve should take full capacity")
