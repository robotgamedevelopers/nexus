"""Game Layer S2: fleet play capability gates (fleet.run) and reservation policy hooks (reserve.set)."""

READ_VERBS = ["machines", "host", "tailnet", "rented", "status"]
WRITE_VERBS = ["deploy", "restart", "sync", "play", "update"]

def decide_fleet_play(context):
    verb = context.get("verb", "")
    is_admin = bool(context.get("is_admin", False))
    is_child = bool(context.get("is_child", False))

    if verb in READ_VERBS:
        return {"allowed": True, "capability": "fleet.read"}
    if verb in WRITE_VERBS:
        if not is_admin or is_child:
            return {"allowed": False, "reason": "FLEET REFUSED: '" + verb + "' requires non-child admin seat"}
        return {"allowed": True, "capability": "fleet.run"}
    return {"allowed": False, "reason": "FLEET REFUSED: unknown fleet verb '" + verb + "'"}

def decide_fleet_secrets(context):
    # nexus_fleet secrets is secrets.exec. is_child is the connection, not the request.
    secrets = context.get("secrets", [])
    if type(secrets) != "list":
        return {"allowed": False, "reason": "FLEET REFUSED: secrets must be a list"}
    if len(secrets) == 0:
        return {"allowed": True, "capability": "fleet.read"}
    is_admin = bool(context.get("is_admin", False))
    is_child = bool(context.get("is_child", False))
    if not is_admin or is_child:
        return {"allowed": False, "reason": "v2-secrets-exec-scope: nexus_secrets exec requires non-child admin seat; use brokered tools"}
    return {"allowed": True, "capability": "secrets.exec"}

def decide_reserve_grant(context):
    slots = int(context.get("slots", 1))
    capacity = int(context.get("capacity", 8))
    exclusive = bool(context.get("exclusive", False))
    is_child = bool(context.get("is_child", False))
    minutes = int(context.get("minutes", 30))

    if slots < 1 or slots > capacity:
        return {"allowed": False, "reason": "RESERVE REFUSED: slots must be 1.." + str(capacity)}
    if minutes < 1 or minutes > 180:
        return {"allowed": False, "reason": "RESERVE REFUSED: lease minutes must be 1..180"}
    if is_child and exclusive:
        return {"allowed": False, "reason": "RESERVE REFUSED: child subagents cannot take exclusive host leases"}
    return {"allowed": True, "slots": capacity if exclusive else slots, "exclusive": exclusive, "minutes": minutes}

def test_fleet_hooks_policy():
    if not decide_fleet_play({"verb": "machines", "is_admin": False, "is_child": True})["allowed"]:
        fail("read fleet verb must allow child/non-admin")
    if decide_fleet_play({"verb": "deploy", "is_admin": False, "is_child": False})["allowed"]:
        fail("non-admin deploy must refuse")
    if decide_fleet_play({"verb": "deploy", "is_admin": True, "is_child": True})["allowed"]:
        fail("child admin deploy must refuse")
    if not decide_fleet_play({"verb": "deploy", "is_admin": True, "is_child": False})["allowed"]:
        fail("admin deploy should succeed")
    if decide_reserve_grant({"slots": 1, "capacity": 8, "exclusive": True, "is_child": True})["allowed"]:
        fail("child exclusive reserve must refuse")
    c = decide_reserve_grant({"slots": 6, "capacity": 8, "exclusive": False, "is_child": True})
    if not c["allowed"] or c["slots"] != 6:
        fail("child takes 6 of 8 slots: no per-child count, row 3.9")
    g = decide_reserve_grant({"slots": 2, "capacity": 8, "exclusive": True, "is_child": False, "minutes": 60})
    if not g["allowed"] or g["slots"] != 8:
        fail("admin exclusive reserve should take full capacity")
    if decide_fleet_secrets({"secrets": ["API_KEY"], "is_admin": True, "is_child": True})["allowed"]:
        fail("child admin fleet secrets must refuse")
    if decide_fleet_secrets({"secrets": ["API_KEY"], "is_admin": False, "is_child": False})["allowed"]:
        fail("non-admin fleet secrets must refuse")
    if not decide_fleet_secrets({"secrets": ["API_KEY"], "is_admin": True, "is_child": False})["allowed"]:
        fail("non-child admin fleet secrets must allow")
    if not decide_fleet_secrets({"secrets": [], "is_admin": True, "is_child": True})["allowed"]:
        fail("empty secrets list is not secrets.exec")
    if decide_fleet_secrets({"secrets": "X", "is_admin": True, "is_child": False})["allowed"]:
        fail("non-list secrets must refuse")
