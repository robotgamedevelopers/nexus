"""Game Layer S4: bus roles, duty (on/available/off), relies_on routing, 0%/blocked wakes, and quiet peer turns."""

VALID_ROLES = ["coordinator", "worker", "reviewer", "judge"]
VALID_DUTY = ["on", "available", "off"]
_BAD_CTRL = "\u0000\u0001\u0002\u0003\u0004\u0005\u0006\u0007\u0008\u0009\u000a\u000b\u000c\u000d\u000e\u000f\u0010\u0011\u0012\u0013\u0014\u0015\u0016\u0017\u0018\u0019\u001a\u001b\u001c\u001d\u001e\u001f\u007f"

def _has_ctrl(s):
    for i in range(len(_BAD_CTRL)):
        if _BAD_CTRL[i] in s:
            return True
    return False

def route_bus_message(msg, roster):
    """Decides delivery target, wake urgency, and relies_on escalation."""
    if type(msg) != "dict" or type(roster) != "dict":
        return {"ok": False, "reason": "BUS REFUSED: invalid message or roster"}
    to_name = msg.get("to", "")
    sender = msg.get("from", "")
    body = msg.get("body", "")
    subject = msg.get("subject", "")

    if type(to_name) != "string" or type(sender) != "string" or type(body) != "string" or type(subject) != "string":
        return {"ok": False, "reason": "BUS REFUSED: non-string message fields"}
    if not to_name or not sender or _has_ctrl(to_name) or _has_ctrl(sender):
        return {"ok": False, "reason": "BUS REFUSED: invalid or empty sender/recipient"}

    target = roster.get(to_name)
    if type(target) != "dict":
        return {"ok": False, "reason": "BUS REFUSED: unknown recipient '" + to_name + "'"}
    role = target.get("role", "worker")
    duty = target.get("duty", "available")
    if role not in VALID_ROLES or duty not in VALID_DUTY:
        return {"ok": False, "reason": "BUS REFUSED: invalid role or duty for '" + to_name + "'"}
    if duty == "off":
        return {"ok": False, "reason": "recipient '" + to_name + "' is duty=off"}

    low = (subject + " " + body).lower()
    is_blocked = "0%" in low or "blocked" in low or "failed" in low
    priority = "immediate" if (is_blocked or duty == "on") else "normal"

    notify_peers = []
    relies_on = target.get("relies_on", [])
    if is_blocked and type(relies_on) == "list":
        for dep in relies_on:
            if type(dep) != "string" or dep == to_name or dep in notify_peers:
                continue
            dep_info = roster.get(dep)
            if type(dep_info) == "dict" and dep_info.get("duty", "off") != "off":
                notify_peers.append(dep)

    return {
        "ok": True,
        "to": to_name,
        "from": sender,
        "priority": priority,
        "immediate_friend_note": is_blocked,
        "notify_relies_on": notify_peers,
        "deliver_as_peer": True,
    }

def finish_turn_visibility(turn, hide_mode = "fold"):
    """Peer-talk visibility rules (docs/peer-talk.md / models/PeerTalk.tla): quiet empty peer turns never ping human."""
    if type(turn) != "dict":
        return {"show_to_human": False, "ping_human": False, "suppress_gap": True}
    origin = turn.get("origin", "person")
    human_steered = bool(turn.get("human_steered", False))
    raw_end = turn.get("end_text", "")
    end_text = raw_end.strip() if type(raw_end) == "string" else ""

    if origin == "person" or human_steered:
        return {"show_to_human": True, "ping_human": True, "suppress_gap": False}

    # Peer-opened turn not steered by the person:
    if hide_mode == "show":
        return {"show_to_human": True, "ping_human": end_text != "", "suppress_gap": False}

    # Question to the person shows whole once finished; silent/peer-chatter stays completely folded and quiet!
    if end_text.endswith("?"):
        return {"show_to_human": True, "ping_human": True, "suppress_gap": False}

    return {"show_to_human": False, "ping_human": False, "suppress_gap": True}

def test_bus_routing_tool():
    roster = {
        "emma": {"role": "coordinator", "duty": "on", "relies_on": []},
        "rowan": {"role": "worker", "duty": "available", "relies_on": ["emma", "rowan", "emma"]},
        "stella": {"role": "reviewer", "duty": "off", "relies_on": []},
    }
    r_off = route_bus_message({"from": "emma", "to": "stella", "subject": "hi", "body": "check"}, roster)
    if r_off["ok"]:
        fail("duty=off recipient must not deliver")
    if route_bus_message({"from": "", "to": "rowan", "subject": "hi", "body": "ok"}, roster)["ok"]:
        fail("empty sender must refuse")
    if route_bus_message({"from": "emma", "to": ["rowan"], "subject": "hi", "body": "ok"}, roster)["ok"]:
        fail("non-string recipient must refuse cleanly")

    r_blk = route_bus_message({"from": "emma", "to": "rowan", "subject": "status", "body": "0% progress, blocked on CI"}, roster)
    if not r_blk["ok"] or not r_blk["immediate_friend_note"] or r_blk["priority"] != "immediate" or r_blk["notify_relies_on"] != ["emma"]:
        fail("blocked / 0% must trigger deduplicated, non-self relies_on")

    # Quiet peer turn checks (peer-talk.md)
    v_quiet = finish_turn_visibility({"origin": "peer", "human_steered": False, "end_text": ""}, "fold")
    v_chatter = finish_turn_visibility({"origin": "peer", "human_steered": False, "end_text": "told rowan on bus."}, "fold")
    v_ask = finish_turn_visibility({"origin": "peer", "human_steered": False, "end_text": "Should we rotate keys?"}, "fold")
    v_steer = finish_turn_visibility({"origin": "peer", "human_steered": True, "end_text": ""}, "fold")
    if v_quiet["ping_human"] or v_quiet["show_to_human"] or not v_quiet["suppress_gap"]:
        fail("empty peer turn must remain quiet and hidden")
    if v_chatter["ping_human"] or v_chatter["show_to_human"]:
        fail("non-question peer chatter must stay folded in hide mode")
    if not v_ask["show_to_human"] or not v_ask["ping_human"]:
        fail("peer turn ending with question must surface to human")
    if not v_steer["show_to_human"] or not v_steer["ping_human"]:
        fail("human-steered peer turn must surface to human")
