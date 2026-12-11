"""Game Layer S4: bus roles, duty (on/available/off), relies_on routing, 0%/blocked wakes, and quiet peer turns."""

VALID_ROLES = ["coordinator", "worker", "reviewer", "judge"]
VALID_DUTY = ["on", "available", "off"]

def route_bus_message(msg, roster):
    """Decides delivery target, wake urgency, and relies_on escalation."""
    to_name = msg.get("to", "")
    sender = msg.get("from", "")
    from_session = msg.get("from_session", "")
    target_session = msg.get("target_session", "")
    body = msg.get("body", "")
    subject = msg.get("subject", "")

    if not sender:
        return {"ok": False, "reason": "BUS REFUSED: sender is required"}
    if to_name == sender and from_session and target_session == from_session:
        return {"ok": False, "code": "SELF_DELIVERY", "reason": "BUS REFUSED: cannot send to the sending session itself"}

    target = roster.get(to_name)
    if target == None:
        return {"ok": False, "reason": "BUS REFUSED: unknown recipient '" + to_name + "'"}
    role = target.get("role", "worker")
    duty = target.get("duty", "available")
    if role not in VALID_ROLES or duty not in VALID_DUTY:
        return {"ok": False, "reason": "BUS REFUSED: invalid role or duty for '" + to_name + "'"}
    if bool(target.get("stopped", False)):
        return {"ok": False, "code": "STOPPED", "reason": "STOPPED: recipient '" + to_name + "' is stopped until the person acts"}
    if duty == "off":
        return {"ok": False, "reason": "recipient '" + to_name + "' is duty=off"}

    low = (subject + " " + body).lower()
    is_blocked = "0%" in low or "blocked" in low or "failed" in low
    priority = "immediate" if (is_blocked or duty == "on") else "normal"

    notify_peers = []
    relies_on = target.get("relies_on", [])
    if is_blocked:
        for dep in relies_on:
            dep_info = roster.get(dep)
            if dep_info != None and dep_info.get("duty", "off") != "off" and not bool(dep_info.get("stopped", False)):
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
    origin = turn.get("origin", "person")
    human_steered = bool(turn.get("human_steered", False))
    end_text = turn.get("end_text", "").strip()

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
        "rowan": {"role": "worker", "duty": "available", "relies_on": ["emma"]},
        "stella": {"role": "reviewer", "duty": "off", "relies_on": []},
    }
    r_off = route_bus_message({"from": "emma", "to": "stella", "subject": "hi", "body": "check"}, roster)
    if r_off["ok"]:
        fail("duty=off recipient must not deliver")

    r_blk = route_bus_message({"from": "emma", "to": "rowan", "subject": "status", "body": "0% progress, blocked on CI"}, roster)
    if not r_blk["ok"] or not r_blk["immediate_friend_note"] or r_blk["priority"] != "immediate" or "emma" not in r_blk["notify_relies_on"]:
        fail("blocked / 0% must trigger immediate friend_note and relies_on")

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

    # Stay-stopped recipient returns STOPPED receipt and is skipped in relies_on escalation
    roster_stopped = {
        "emma": {"role": "coordinator", "duty": "on", "stopped": True, "relies_on": []},
        "rowan": {"role": "worker", "duty": "available", "stopped": False, "relies_on": ["emma"]},
    }
    r_stp = route_bus_message({"from": "rowan", "to": "emma", "subject": "hi", "body": "ping"}, roster_stopped)
    if r_stp["ok"] or r_stp.get("code") != "STOPPED":
        fail("stopped recipient must return STOPPED receipt")
    r_esc = route_bus_message({"from": "emma", "to": "rowan", "subject": "status", "body": "0% blocked"}, roster_stopped)
    if not r_esc["ok"] or "emma" in r_esc["notify_relies_on"]:
        fail("stopped relies_on peer must not be woken by escalation")

    # No-self-delivery on tab-addressed send to same session (v1 #1170)
    r_self = route_bus_message({"from": "rowan", "from_session": "s1", "to": "rowan", "target_session": "s1", "subject": "loop", "body": "x"}, roster_stopped)
    if r_self["ok"] or r_self.get("code") != "SELF_DELIVERY":
        fail("tab-addressed send to own sending session must be refused")
