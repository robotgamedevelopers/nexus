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

def _has_ctrl(s):
    for ch in s.elems():
        if ch < " " or ch == "\u007f":
            return True
    return False

def _is_str(v, allow_empty = True, reject_ctrl = True):
    if type(v) != "string":
        return False
    if not allow_empty and not v:
        return False
    if reject_ctrl and _has_ctrl(v):
        return False
    return True

def _is_num(v):
    return type(v) in ("int", "float") and not (type(v) == "float" and str(v).lower() in ("nan", "inf", "-inf", "+inf"))

def _bad(why):
    return {"ok": False, "code": "bad_request", "why": why}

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
    if not _is_str(caller, allow_empty = False):
        return _bad("caller must be a non-empty string without control chars")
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
    ident = meta_rec["value"].get("identity") if (meta_rec["exists"] and type(meta_rec["value"]) == "dict") else None
    email = ident.get("email", "") if type(ident) == "dict" else ""
    ident_ok = type(email) == "string" and bool(email)
    lines.append(("CHECK OK: identity " + email) if ident_ok else "CHECK RED: sprint identity missing (run identity)")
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
    if not _is_str(target, allow_empty = True) or type(full) != "bool":
        return _bad("invalid show arguments")
    if target:
        for prefix in [KEY_CARD, KEY_ROW, KEY_STREAM, KEY_JUDGE, KEY_CONSUMER]:
            r = store_get(prefix + target)
            if r["exists"]:
                return {"ok": True, "record": r["value"]}
        return {"ok": False, "code": "not_found", "why": "no record named " + target}
    lines = []
    for item in store_prefix(KEY_STREAM):
        st = item["value"]
        lines.append("stream=" + st["name"] + " active=" + str(stream_active_count(st["name"])) + " done=" + str(st.get("done_emitted", False)))
    for item in store_prefix(KEY_CARD):
        c = item["value"]
        head = c.get("head_sha") or ""
        lines.append("card=" + c["id"] + " stream=" + c["stream"] + " state=" + c["state"] + " head=" + str(head)[:8])
    return {"ok": True, "text": _cap_lines(lines, full)}

def verb_queue(state_filter = "", full = False):
    if not _is_str(state_filter, allow_empty = True) or type(full) != "bool":
        return _bad("invalid queue arguments")
    lines = []
    for item in store_prefix(KEY_CARD):
        c = item["value"]
        if state_filter and c["state"] != state_filter:
            continue
        lines.append(c["id"] + " stream=" + c["stream"] + " state=" + c["state"] + " tier=" + c["tier"])
    return {"ok": True, "count": len(lines), "text": _cap_lines(lines, full)}

def dispatch(action, params = {}, caller = "", now_ms = 0):
    if type(action) != "string" or type(params) != "dict" or not _is_str(caller, allow_empty = True) or type(now_ms) != "int" or now_ms < 0:
        return _bad("invalid sprint MCP argument types")
    if action == "identity":
        if "name" not in params and "email" not in params:
            meta_rec = store_get(KEY_META)
            ident = meta_rec["value"].get("identity", {"name": "", "email": ""}) if (meta_rec["exists"] and type(meta_rec["value"]) == "dict") else {"name": "", "email": ""}
            return {"ok": True, "identity": ident}
        name = params.get("name", "")
        email = params.get("email", "")
        reason = params.get("reason", "set identity")
        if not _is_str(name, reject_ctrl = False) or not _is_str(email, reject_ctrl = False) or not _is_str(reason, reject_ctrl = False):
            return _bad("invalid identity argument types")
        return set_identity(name, email, reason)
    if action == "hook":
        role = params.get("role", "")
        sess = params.get("session", "")
        kind = params.get("kind", "ai")
        tiers = params.get("tiers", ["pro"])
        held = params.get("held", None)
        take_over = params.get("take_over", False)
        if not _is_str(role) or not _is_str(sess) or not _is_str(kind) or type(tiers) not in ("list", "tuple") or (held != None and type(held) != "bool") or type(take_over) != "bool":
            return _bad("invalid hook argument types")
        return hook_seat(caller, role, sess, kind, list(tiers), held, take_over)
    if action == "rehook":
        seat = params.get("seat", caller)
        sess = params.get("session", "")
        if not _is_str(seat) or not _is_str(sess):
            return _bad("invalid rehook argument types")
        return rehook_seat(seat, sess, now_ms)
    if action == "unhook":
        seat = params.get("seat", "")
        if not _is_str(seat):
            return _bad("invalid unhook argument types")
        return unhook_seat(caller, seat)
    if action == "hold":
        kind = params.get("kind", "row")
        target = params.get("target", "")
        reason = params.get("reason", "")
        if not _is_str(kind) or not _is_str(target) or not _is_str(reason, reject_ctrl = False):
            return _bad("invalid hold argument types")
        return hold_target(caller, kind, target, reason)
    if action == "unhold":
        kind = params.get("kind", "row")
        target = params.get("target", "")
        reason = params.get("reason", "")
        if not _is_str(kind) or not _is_str(target) or not _is_str(reason, reject_ctrl = False):
            return _bad("invalid unhold argument types")
        return unhold_target(caller, kind, target, reason)
    if action == "next":
        return verb_next(caller)
    if action == "take":
        cons = params.get("consumer", "")
        gen = params.get("gen", 0)
        if not _is_str(cons) or type(gen) != "int":
            return _bad("invalid take argument types")
        return take_consumer(cons, gen, caller, now_ms)
    if action == "finish":
        cons = params.get("consumer", "")
        gen = params.get("gen", 0)
        head = params.get("head", "")
        report = params.get("report", "")
        usage = params.get("usage", "")
        cost_usd = params.get("cost_usd", 0.0)
        failed = params.get("failed", False)
        reason = params.get("reason", "")
        if not _is_str(cons) or type(gen) != "int" or not _is_str(head) or not _is_str(report, reject_ctrl = False) or not _is_str(usage, reject_ctrl = False) or not _is_num(cost_usd) or type(failed) != "bool" or not _is_str(reason, reject_ctrl = False):
            return _bad("invalid finish argument types")
        return finish_work(cons, gen, caller, head, report, usage, cost_usd, failed, reason, now_ms)
    if action == "read":
        cons = params.get("consumer", "")
        gen = params.get("gen", 0)
        answer = params.get("answer", "")
        finding = params.get("finding", "")
        usage = params.get("usage", "")
        cost_usd = params.get("cost_usd", 0.0)
        if not _is_str(cons) or type(gen) != "int" or not _is_str(answer) or not _is_str(finding, reject_ctrl = False) or not _is_str(usage, reject_ctrl = False) or not _is_num(cost_usd):
            return _bad("invalid read argument types")
        return submit_read(cons, gen, caller, answer, finding, usage, cost_usd, now_ms)
    if action == "land":
        card = params.get("card", "")
        head = params.get("head", "")
        reason = params.get("reason", "")
        if not _is_str(card) or not _is_str(head) or not _is_str(reason, reject_ctrl = False):
            return _bad("invalid land argument types")
        return land_card(card, caller, True, head, reason, now_ms)
    if action == "release":
        cons = params.get("consumer", "")
        gen = params.get("gen", 0)
        reason = params.get("reason", "")
        head = params.get("head", "")
        if not _is_str(cons) or type(gen) != "int" or not _is_str(reason, reject_ctrl = False) or not _is_str(head):
            return _bad("invalid release argument types")
        return release_consumer(caller, cons, gen, reason, head)
    if action == "replace":
        old_c = params.get("old", "")
        by_c = params.get("by", "")
        reason = params.get("reason", "")
        waived = params.get("waived", [])
        relinked = params.get("relinked", {})
        if not _is_str(old_c) or not _is_str(by_c) or not _is_str(reason, reject_ctrl = False) or type(waived) not in ("list", "tuple") or type(relinked) != "dict":
            return _bad("invalid replace argument types")
        return replace_card(caller, old_c, by_c, reason, list(waived), relinked)
    if action == "judge":
        jid = params.get("judge", "")
        choice = params.get("choice", "")
        reason = params.get("reason", "")
        if not _is_str(jid) or not _is_str(choice) or not _is_str(reason, reject_ctrl = False):
            return _bad("invalid judge argument types")
        return judge_decision(caller, jid, choice, reason)
    if action == "retry":
        jid = params.get("judge", "")
        reason = params.get("reason", "retry")
        if not _is_str(jid) or not _is_str(reason, reject_ctrl = False):
            return _bad("invalid retry argument types")
        return retry_judgement(caller, jid, reason)
    if action == "show":
        return verb_show(params.get("target", ""), params.get("full", False))
    if action == "queue":
        return verb_queue(params.get("state", ""), params.get("full", False))
    if action == "check":
        return verb_check()
    if action == "stream add":
        stream = params.get("stream", "")
        repo = params.get("repo", "")
        base = params.get("base", "main")
        base_sha = params.get("base_sha", "")
        mode = params.get("mode", "auto")
        forge = params.get("forge", "github")
        land = params.get("land", "main")
        gates = params.get("gates", [])
        if not _is_str(stream) or not _is_str(repo) or not _is_str(base) or not _is_str(base_sha) or not _is_str(mode) or not _is_str(forge) or not _is_str(land) or type(gates) not in ("list", "tuple"):
            return _bad("invalid stream add argument types")
        return add_stream(stream, repo, base, base_sha, mode, forge, land, list(gates))
    if action == "add":
        stream = params.get("stream", "")
        card = params.get("card", "")
        paths = params.get("paths", [])
        done_when = params.get("done_when", [])
        needs = params.get("needs", [])
        tier = params.get("tier", "pro")
        prio = params.get("priority", 50)
        kind = params.get("kind", "producer")
        if not _is_str(stream) or not _is_str(card) or type(paths) not in ("list", "tuple") or type(done_when) not in ("list", "tuple") or type(needs) not in ("list", "tuple") or not _is_str(tier) or type(prio) != "int" or not _is_str(kind):
            return _bad("invalid add argument types")
        return add_card(stream, card, list(paths), list(done_when), list(needs), tier, prio, kind)
    if action == "playbook":
        role = params.get("role", "worker")
        if not _is_str(role):
            return _bad("invalid playbook role")
        return {"ok": True, "text": render_playbook(role)}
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
    assert_eq(dispatch("show", {"target": 123}, "emma")["code"], "bad_request", "non-string show target refused")
    assert_eq(dispatch("show", {"target": "c1\nbad"}, "emma")["code"], "bad_request", "control char show target refused")
    assert_eq(dispatch("queue", {"state": 123}, "emma")["code"], "bad_request", "non-string queue state refused")
    assert_eq(dispatch("identity", {"name": "Emma", "email": "e@x.com", "reason": 123}, "emma")["code"], "bad_request", "non-string reason refused")
    assert_eq(dispatch("hook", {"role": "worker", "tiers": "pro"}, "w1")["code"], "bad_request", "non-list tiers refused")
    assert_eq(dispatch("next", {}, "")["code"], "bad_request", "empty caller refused in verb_next")
    assert_eq(dispatch("playbook", {"role": 123}, "emma")["code"], "bad_request", "non-string playbook role refused")
    assert_eq(dispatch("next", {}, "emma", -1)["code"], "bad_request", "negative now_ms refused")
