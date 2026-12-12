"""Game Layer S9: Non-UI MCP sprint verbs (summary capping, next, check, hooks, and transitions)."""

load(
    "game/sprint/schema.star",
    "ACTIVE_CARD_STATES",
    "KEY_CARD",
    "KEY_CONSUMER",
    "KEY_JUDGE",
    "KEY_META",
    "KEY_ROW",
    "KEY_STREAM",
)
load(
    "game/sprint/card_machine.star",
    "add_card",
    "add_stream",
    "finish_work",
    "hold_target",
    "hook_seat",
    "judge_decision",
    "land_card",
    "rehook_seat",
    "release_consumer",
    "replace_card",
    "retry_judgement",
    "set_identity",
    "stream_active_count",
    "submit_read",
    "take_consumer",
    "unhold_target",
    "unhook_seat",
)
load("game/sprint/playbook.star", "render_playbook")

SUMMARY_CAP_BYTES = 16 * 1024

def _cap_lines(lines, full = False):
    text = "\n".join(lines)
    if full or len(text) <= SUMMARY_CAP_BYTES:
        return text
    kept = []
    size = 0
    for l in lines:
        if size + len(l) + 1 > SUMMARY_CAP_BYTES - 128:
            break
        kept.append(l)
        size += len(l) + 1
    kept.append("nexus: summary capped at 16 KB (" + str(len(text)) + " bytes total); pass full=True")
    return "\n".join(kept)

def verb_next(caller):
    r_rec = store_get(KEY_ROW + caller)
    if not r_rec["exists"] or r_rec["value"]["role"] == "none" or r_rec["value"]["session"] == "":
        return {"ok": True, "action": "hook", "command": "nexus_sprint hook --as " + caller + " --role worker|coordinator"}
    row = r_rec["value"]
    if row["role"] == "coordinator":
        # Open judgements first, then ready_to_land manual/hand cards, else idle.
        for item in store_prefix(KEY_JUDGE):
            j = item["value"]
            if j["state"] == "open":
                return {"ok": True, "action": "judge", "command": "nexus_sprint judge " + j["id"] + " <choice> --reason \"...\""}
        for item in store_prefix(KEY_CARD):
            c = item["value"]
            if c["state"] == "ready_to_land":
                return {"ok": True, "action": "land", "command": "nexus_sprint land " + c["id"] + " --head " + c["head_sha"] + " --reason \"...\""}
        return {"ok": True, "action": "idle", "command": "idle (coordinator held=" + str(row["held"]) + ")"}

    if len(row["hand"]) > 0:
        cid = row["hand"][0]
        c_rec = store_get(KEY_CONSUMER + cid)
        if c_rec["exists"]:
            cons = c_rec["value"]
            ref = cons["id"] + "@" + str(cons["gen"])
            if cons["state"] == "dealt":
                return {"ok": True, "action": "take", "command": "nexus_sprint take " + ref + " --as " + caller}
            if cons["kind"] == "work":
                return {"ok": True, "action": "finish", "command": "nexus_sprint finish " + ref + " --head <sha> --as " + caller}
            return {"ok": True, "action": "read", "command": "nexus_sprint read " + ref + " yes|fix --as " + caller}
    return {"ok": True, "action": "wait", "command": "wait for deal"}

def verb_check():
    lines = []
    meta_rec = store_get(KEY_META)
    ident_ok = meta_rec["exists"] and bool(meta_rec["value"]["identity"]["email"])
    lines.append(("CHECK OK: identity " + meta_rec["value"]["identity"]["email"]) if ident_ok else "CHECK RED: sprint identity missing (run identity)")
    red = 0 if ident_ok else 1

    for s_item in store_prefix(KEY_STREAM):
        st = s_item["value"]
        sha = edges_base_sha(st["name"])
        if sha:
            lines.append("CHECK OK: stream " + st["name"] + " base=" + sha[:8] + " active=" + str(stream_active_count(st["name"])))
        else:
            lines.append("CHECK RED: stream " + st["name"] + " origin unreadable")
            red += 1

    for item in store_prefix(KEY_CARD):
        c = item["value"]
        if c["state"] == "working":
            r_rec = store_get(KEY_ROW + c["owner_seat"])
            if not r_rec["exists"] or not r_rec["value"]["online"]:
                lines.append("CHECK RED: card " + c["id"] + " stuck on offline " + c["owner_seat"])
                red += 1
    return {"ok": red == 0, "red": red, "text": "\n".join(lines)}

def verb_show(target = "", full = False):
    if target:
        for prefix in [KEY_CARD, KEY_ROW, KEY_STREAM, KEY_JUDGE, KEY_CONSUMER]:
            r = store_get(prefix + target)
            if r["exists"]:
                return {"ok": True, "record": r["value"]}
        return {"ok": False, "code": "not_found", "why": "no record named " + target}
    lines = []
    for item in store_prefix(KEY_STREAM):
        st = item["value"]
        lines.append("stream=" + st["name"] + " active=" + str(stream_active_count(st["name"])) + " done=" + str(st["done_emitted"]))
    for item in store_prefix(KEY_CARD):
        c = item["value"]
        lines.append("card=" + c["id"] + " stream=" + c["stream"] + " state=" + c["state"] + " head=" + c["head_sha"][:8])
    return {"ok": True, "text": _cap_lines(lines, full)}

def verb_queue(state_filter = "", full = False):
    lines = []
    for item in store_prefix(KEY_CARD):
        c = item["value"]
        if state_filter and c["state"] != state_filter:
            continue
        lines.append(c["id"] + " stream=" + c["stream"] + " state=" + c["state"] + " tier=" + c["tier"])
    return {"ok": True, "count": len(lines), "text": _cap_lines(lines, full)}

def dispatch(action, params = {}, caller = "", now_ms = 0):
    if type(action) != "string" or type(params) != "dict" or type(caller) != "string" or type(now_ms) != "int":
        return {"ok": False, "code": "bad_request", "why": "invalid sprint MCP argument types"}
    if action == "identity":
        if "name" not in params and "email" not in params:
            _, meta = store_get(KEY_META)["version"], store_get(KEY_META)["value"] if store_get(KEY_META)["exists"] else {"identity": {"name": "", "email": ""}}
            return {"ok": True, "identity": meta["identity"]}
        return set_identity(params.get("name", ""), params.get("email", ""), params.get("reason", "set identity"))
    if action == "hook":
        return hook_seat(caller, params.get("role", ""), params.get("session", ""), params.get("kind", "ai"), params.get("tiers", ["pro"]), take_over = params.get("take_over", False))
    if action == "rehook":
        return rehook_seat(params.get("seat", caller), params.get("session", ""), now_ms)
    if action == "unhook":
        return unhook_seat(caller, params.get("seat", ""))
    if action == "hold":
        return hold_target(caller, params.get("kind", "row"), params.get("target", ""), params.get("reason", ""))
    if action == "unhold":
        return unhold_target(caller, params.get("kind", "row"), params.get("target", ""), params.get("reason", ""))
    if action == "next":
        return verb_next(caller)
    if action == "take":
        return take_consumer(params.get("consumer", ""), params.get("gen", 0), caller, now_ms)
    if action == "finish":
        return finish_work(params.get("consumer", ""), params.get("gen", 0), caller, params.get("head", ""), params.get("report", ""), params.get("usage", ""), params.get("cost_usd", 0.0), params.get("failed", False), params.get("reason", ""), now_ms)
    if action == "read":
        return submit_read(params.get("consumer", ""), params.get("gen", 0), caller, params.get("answer", ""), params.get("finding", ""), params.get("usage", ""), params.get("cost_usd", 0.0), now_ms)
    if action == "land":
        return land_card(params.get("card", ""), caller, True, params.get("head", ""), params.get("reason", ""), now_ms)
    if action == "release":
        return release_consumer(caller, params.get("consumer", ""), params.get("gen", 0), params.get("reason", ""), params.get("head", ""))
    if action == "replace":
        return replace_card(caller, params.get("old", ""), params.get("by", ""), params.get("reason", ""), params.get("waived", []), params.get("relinked", {}))
    if action == "judge":
        return judge_decision(caller, params.get("judge", ""), params.get("choice", ""), params.get("reason", ""))
    if action == "retry":
        return retry_judgement(caller, params.get("judge", ""), params.get("reason", "retry"))
    if action == "show":
        return verb_show(params.get("target", ""), params.get("full", False))
    if action == "queue":
        return verb_queue(params.get("state", ""), params.get("full", False))
    if action == "check":
        return verb_check()
    if action == "stream add":
        return add_stream(params.get("stream", ""), params.get("repo", ""), params.get("base", "main"), params.get("base_sha", ""), params.get("mode", "auto"), params.get("forge", "github"), params.get("land", "main"), params.get("gates", []))
    if action == "add":
        return add_card(params.get("stream", ""), params.get("card", ""), params.get("paths", []), params.get("done_when", []), params.get("needs", []), params.get("tier", "pro"), params.get("priority", 50), params.get("kind", "producer"))
    if action == "playbook":
        return {"ok": True, "text": render_playbook(params.get("role", "worker"))}
    return {"ok": False, "code": "unknown_verb", "why": "unknown sprint verb: " + str(action)}

def test_mcp_verbs_end_to_end():
    store_reset()
    b0 = "1111111111111111111111111111111111111111"
    h1 = "aaaa111111111111111111111111111111111111"
    edges_setup_stream("s1", b0)
    bus_set_session("emma", "bus-0")
    bus_set_session("w1", "bus-1")
    bus_set_session("w2", "bus-2")

    assert_eq(dispatch("next", {}, "w1")["action"], "hook", "unhooked next -> hook")
    assert_true(dispatch("hook", {"role": "coordinator"}, "emma")["ok"], "hook coord")
    assert_true(dispatch("identity", {"name": "Emma", "email": "emma@example.com", "reason": "init"}, "emma")["ok"], "identity")
    assert_true(dispatch("hook", {"role": "worker"}, "w1")["ok"], "hook w1")
    assert_true(dispatch("hook", {"role": "worker"}, "w2")["ok"], "hook w2")
    assert_true(dispatch("stream add", {"stream": "s1", "repo": "mas-bandwidth/nexus", "base_sha": b0}, "emma")["ok"], "stream add")
    assert_true(dispatch("add", {"stream": "s1", "card": "c1", "paths": ["game/sprint/a.star"], "done_when": ["ok"]}, "emma")["ok"], "add c1")
    assert_true(dispatch("check", {}, "emma")["ok"], "check green")
    assert_eq(dispatch("queue", {}, "emma")["count"], 1, "queue count == 1")
    assert_eq(dispatch("next", {}, "emma")["action"], "idle", "coord idle held=True")
    assert_true(dispatch("show", {"target": "c1"})["ok"], "show c1")
    assert_true(dispatch("hold", {"kind": "row", "target": "w1", "reason": "pause"}, "emma")["ok"], "hold w1")
    assert_true(dispatch("unhold", {"kind": "row", "target": "w1", "reason": "resume"}, "emma")["ok"], "unhold w1")
    assert_eq(dispatch("unknown-cmd", {}, "emma")["code"], "unknown_verb", "unknown verb refused")

def test_held_seat_cannot_lift_its_own_hold():
    # held is server-owned: only the coordinator's hold/unhold verbs move it. A held seat that unhooks and
    # hooks again, asking for held=false, stays held; asking for held=true does not hold an unheld seat.
    store_reset()
    edges_setup_stream("s1", "1111111111111111111111111111111111111111")
    bus_set_session("emma", "bus-0")
    bus_set_session("bob", "bus-1")
    bus_set_session("carol", "bus-2")
    assert_true(dispatch("hook", {"role": "coordinator"}, "emma")["ok"], "hook coord")
    assert_true(dispatch("identity", {"name": "Emma", "email": "emma@example.com", "reason": "init"}, "emma")["ok"], "identity")
    assert_true(dispatch("hook", {"role": "worker"}, "bob")["ok"], "hook bob")
    assert_true(dispatch("hold", {"kind": "row", "target": "bob", "reason": "pause"}, "emma")["ok"], "coord holds bob")
    assert_true(dispatch("unhook", {}, "bob")["ok"], "bob unhooks")
    assert_true(dispatch("hook", {"role": "worker", "session": "bus-1b", "held": False}, "bob")["ok"], "bob hooks again")
    shown = dispatch("show", {"target": "bob"}, "bob")["record"]
    assert_true(shown["held"], "bob stays held after hooking again with held=false")
    assert_eq(shown["hold_reason"], "pause", "hold reason kept")
    assert_true(dispatch("unhold", {"kind": "row", "target": "bob", "reason": "resume"}, "emma")["ok"], "coord unholds bob")
    assert_true(not dispatch("show", {"target": "bob"}, "bob")["record"]["held"], "unhold lifts it")
    # A new seat cannot hold itself (nor, by the same rule, unhold itself) through the hook request.
    assert_true(dispatch("hook", {"role": "worker", "held": True}, "carol")["ok"], "hook carol")
    assert_true(not dispatch("show", {"target": "carol"}, "carol")["record"]["held"], "new worker not held by request")
    # The coordinator's own default hold stays the rule for a new coordinator row.
    assert_true(dispatch("show", {"target": "emma"}, "emma")["record"]["held"], "new coordinator held by default")
