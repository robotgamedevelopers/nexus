"""Game Layer S9 UI: Interactive Sprint Dashboard over S7/S8 Records (non-UI verbs live in mcp_verbs.star)."""

load("game/views/ui_dsl.star", "ui")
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
    "hold_target",
    "judge_decision",
    "land_card",
    "release_consumer",
    "retry_judgement",
    "stream_active_count",
)

DASHBOARD_COMMANDS = [
    ui.command("sprint.land", "Land Ready Card", "Command+Shift+L", "sprint", "sprint.land"),
    ui.command("sprint.release", "Release Dealt Card", "", "sprint", "sprint.release"),
    ui.command("sprint.hold", "Hold Row or Card", "", "sprint", "sprint.hold"),
    ui.command("sprint.retry_card", "Retry Card / Judgement", "Command+Shift+R", "sprint", "sprint.retry_card"),
]

DASHBOARD_WATCHES = [
    KEY_META,
    KEY_STREAM,
    "sprint/streams/",
    KEY_CARD,
    "sprint/cards/",
    KEY_CONSUMER,
    KEY_ROW,
    "sprint/workers/",
    KEY_JUDGE,
    "sprint/merge_queue/",
    "sprint/metrics/",
]

_STATE_GROUPS = {
    "all": [],
    "active": ["waiting", "queued", "working"],
    "review": ["reading", "judging"],
    "merge_queue": ["ready_to_land", "landing"],
    "landed": ["landed"],
    "failed": ["failed", "held", "dropped"],
}

def _safe_str(v, default = ""):
    return v if type(v) == "string" else default

def _safe_list(v):
    return list(v) if type(v) in ("list", "tuple") else []

def _is_retry_eligible_judge(j, active_n = None):
    if type(j) != "dict":
        return False
    if j.get("state") != "open":
        return False
    choices = j.get("choices", None)
    eligible = ("retry" in choices) if type(choices) == "list" else (j.get("kind", "") in ["gate-red", "land-rate"])
    if not eligible:
        return False
    if active_n != None and j.get("kind", "") == "land-rate" and active_n == 0:
        return False
    return True

def _read_multi(prefixes):
    seen = {}
    out = []
    for pfx in prefixes:
        for item in store_prefix(pfx):
            if item["key"] not in seen:
                seen[item["key"]] = True
                out.append(item["value"])
    return out

def _worker_pip_inputs(row, active_consumers):
    has_work = len(_safe_list(row.get("hand"))) > 0
    for c in active_consumers:
        if c.get("seat") == row.get("name") and c.get("state") in ["dealt", "taken"]:
            has_work = True
            break
    return {
        "open_turn": bool(row.get("open_turn", False)) or has_work,
        "queued_prompts": bool(row.get("queued_prompts", False)),
        "queued_wakeable_bus": bool(row.get("queued_wakeable_bus", False)),
        "pending_self_wake": bool(row.get("pending_self_wake", False)),
        "wake_retry_pending": bool(row.get("wake_retry_pending", False)),
        "pending_nexus_own": bool(row.get("pending_nexus_own", False)) or has_work,
        "pending_ssh_job": bool(row.get("pending_ssh_job", False)),
        "goal": row.get("goal", ""),
        "held": bool(row.get("held", False)),
        "link_lost": not bool(row.get("online", True)),
        "credits_out": bool(row.get("credits_out", False)),
    }

def build_sprint_dashboard(state_filter = "all", search_query = "", selected_card_id = "", diff_preview = "", presence_row_width = 360.0):
    state_filter_str = state_filter if (type(state_filter) == "string" and state_filter in _STATE_GROUPS) else "all"
    search_str = search_query if type(search_query) == "string" else ""
    selected_id_str = selected_card_id if type(selected_card_id) == "string" else ""
    diff_str = diff_preview if type(diff_preview) == "string" else ""
    row_w = presence_row_width if (type(presence_row_width) in ("int", "float") and not (type(presence_row_width) == "float" and str(presence_row_width).lower() in ("nan", "inf", "-inf", "+inf")) and presence_row_width > 0) else 360.0

    streams = sorted([x for x in _read_multi([KEY_STREAM, "sprint/streams/"]) if type(x) == "dict"], key = lambda s: _safe_str(s.get("name")))
    cards = sorted([x for x in _read_multi([KEY_CARD, "sprint/cards/"]) if type(x) == "dict"], key = lambda c: (_safe_str(c.get("stream")), _safe_str(c.get("id"))))
    consumers = [x for x in _read_multi([KEY_CONSUMER]) if type(x) == "dict"]
    rows = sorted([x for x in _read_multi([KEY_ROW, "sprint/workers/"]) if type(x) == "dict"], key = lambda r: _safe_str(r.get("name")))
    judges = [x for x in _read_multi([KEY_JUDGE]) if type(x) == "dict"]
    mq_items = _read_multi(["sprint/merge_queue/"])

    meta_rec = store_get(KEY_META)
    meta = meta_rec["value"] if (meta_rec["exists"] and type(meta_rec["value"]) == "dict") else {}
    coord_name = _safe_str(meta.get("coordinator"))

    # Stream telemetry meters + sparklines
    stream_cards = []
    stream_active = {}
    for st in streams:
        sname = _safe_str(st.get("name"))
        scards = [c for c in cards if c.get("stream") == sname]
        landed_n = len([c for c in scards if c.get("state") == "landed"])
        failed_n = len([c for c in scards if c.get("state") == "failed"])
        active_n = len([c for c in scards if c.get("state") in ACTIVE_CARD_STATES])
        stream_active[sname] = active_n
        m_rec = store_get("sprint/metrics/" + sname)
        metrics = m_rec["value"] if (m_rec["exists"] and type(m_rec["value"]) == "dict") else {}
        gph = _safe_list(metrics.get("good_cards_per_hour"))
        jpr = _safe_list(metrics.get("judge_pass_rate"))
        stream_cards.append(ui.card(
            sname,
            ui.column([
                ui.row([
                    ui.badge("active=" + str(active_n), "accent" if active_n > 0 else "success"),
                    ui.badge("failed=" + str(failed_n), "danger" if failed_n > 0 else "muted"),
                    ui.badge("done" if st.get("done_emitted", False) else st.get("mode", "auto"), "neutral"),
                ], gap = 6),
                ui.meter(landed_n, max(1, len(scards)), label = str(landed_n) + "/" + str(len(scards)) + " landed", tone = "success", key = "sprint.m." + sname),
                ui.row([
                    ui.sparkline(gph, label = "good_cards/hr", tone = "accent" if gph else "muted", empty_text = "—", key = "sprint.gph." + sname),
                    ui.sparkline(jpr, label = "judge_pass_%", tone = "success" if jpr else "muted", min_value = 0, max_value = 100, empty_text = "—", key = "sprint.jpr." + sname),
                ], gap = 10),
            ], gap = 6),
            key = "sprint.stream." + sname,
        ))
    if not stream_cards:
        stream_cards.append(ui.empty_state("No active sprint streams", "Add a stream via nexus_sprint stream add."))

    # Worker & coordinator presence strip (R239 + Knight Rider)
    presence_nodes = []
    coord_banner = "unhooked"
    coord_row = None
    fallback_coord_row = None
    for r in rows:
        p_inp = _worker_pip_inputs(r, consumers)
        pip = ui.cursor_pip(p_inp, label = r.get("name", ""), key = "sprint.pip." + r.get("name", ""))
        child_n = r.get("child_agents", 0)
        if type(child_n) != "int" or child_n < 0:
            child_n = 0
        rname = _safe_str(r.get("name"))
        rrole = _safe_str(r.get("role"), "none")
        lamps = 1 + ui.clamp_child_agents(child_n)
        kr = ui.knight_rider(lamps = lamps, active = pip["props"]["look"] == "pulse_blue", label = rrole, max_width_fraction = 2.0 / 3.0, row_width = row_w, key = "sprint.kr." + rname)
        presence_nodes.append(ui.row([pip, kr, ui.badge(r.get("role", "none"), "accent" if r.get("role") == "coordinator" else "neutral")], gap = 6, key = "sprint.worker." + r.get("name", "")))
        if coord_name and r.get("name") == coord_name:
            coord_row = r
        elif not coord_name and r.get("role") == "coordinator" and fallback_coord_row == None:
            fallback_coord_row = r
    active_coord = coord_row if coord_row != None else fallback_coord_row
    if active_coord != None:
        coord_banner = "coordinator=" + _safe_str(active_coord.get("name")) + " held=" + str(bool(active_coord.get("held", False))) + " hand=" + str(len(_safe_list(active_coord.get("hand"))))
    elif coord_name:
        coord_banner = "coordinator=" + coord_name + " (offline)"

    # Filterable card table
    allowed_states = _STATE_GROUPS.get(state_filter_str, [])
    q = search_str.strip().lower()
    filtered_cards = []
    for c in cards:
        if allowed_states and c.get("state") not in allowed_states:
            continue
        if q and q not in _safe_str(c.get("id")).lower() and q not in _safe_str(c.get("stream")).lower() and q not in _safe_str(c.get("owner_seat")).lower():
            continue
        filtered_cards.append(c)

    selected = None
    for c in filtered_cards:
        if _safe_str(c.get("id")) == selected_id_str:
            selected = c
            break
    if selected == None and filtered_cards:
        selected = filtered_cards[0]

    tbl_rows = [{
        "id": _safe_str(c.get("id")),
        "stream": _safe_str(c.get("stream")),
        "state": _safe_str(c.get("state")),
        "attempt": str(c.get("attempt", 1)),
        "owner": _safe_str(c.get("owner_seat")),
        "gates": ("R" if c.get("read_ok", False) else "-") + ("G" if c.get("gate_ok", False) else "-") + ("C" if c.get("ci_ok", False) else "-"),
        "head": _safe_str(c.get("head_sha"))[:8],
    } for c in filtered_cards]

    top_bar = ui.toolbar([
        ui.segmented(["all", "active", "review", "merge_queue", "landed", "failed"], state_filter_str, "sprint.filter_state", key = "sprint.state_seg"),
        ui.search_input(search_str, "Filter cards...", "sprint.search", key = "sprint.search"),
    ], [
        ui.badge(coord_banner, "accent"),
        ui.badge("mq=" + str(len(mq_items)), "neutral"),
    ], key = "sprint.toolbar")

    cards_panel = ui.scroll(
        ui.data_table(
            [
                {"id": "id", "label": "Card"},
                {"id": "stream", "label": "Stream"},
                {"id": "state", "label": "State"},
                {"id": "attempt", "label": "Att"},
                {"id": "owner", "label": "Owner"},
                {"id": "gates", "label": "RGC"},
                {"id": "head", "label": "Head"},
            ],
            tbl_rows,
            row_height = 36,
            selected_id = selected["id"] if selected != None else "",
            on_select = ui.action("sprint.select_card"),
            key = "sprint.cards_table",
        ),
        row_height = 36,
        total_rows = len(tbl_rows),
        viewport_rows = 12,
        key = "sprint.cards_scroll",
    )

    # Judge receipt + inline code_diff drawer
    if selected != None:
        cid = _safe_str(selected.get("id"))
        rel_judges = [j for j in judges if j.get("card_id") == cid]
        open_judges = [j for j in rel_judges if j.get("state") == "open"]
        sel_active_n = stream_active.get(selected.get("stream", ""), 0)
        retry_judges = [j for j in open_judges if _is_retry_eligible_judge(j, sel_active_n)]
        retry_j = retry_judges[-1] if retry_judges else None
        receipt_j = retry_j if retry_j != None else (open_judges[-1] if open_judges else None)
        active_cons = None
        for cs in consumers:
            if cs.get("card_id") == cid and cs.get("state") in ["dealt", "taken"]:
                active_cons = cs
                break
        diff_txt = diff_str if diff_str else ("\n".join(["+ " + _safe_str(p) for p in _safe_list(selected.get("paths")) if type(p) == "string"]))
        action_btns = [
            ui.button("Land", ui.action("sprint.land", {"card": cid, "head": selected.get("head_sha", ""), "reason": "dashboard land"}), variant = "primary", disabled = selected.get("state") != "ready_to_land", key = "sprint.act.land"),
            ui.button("Hold", ui.action("sprint.hold", {"kind": "card", "target": cid, "reason": "dashboard hold"}), variant = "default", key = "sprint.act.hold"),
        ]
        if active_cons != None:
            action_btns.append(ui.button("Release", ui.action("sprint.release", {"consumer": active_cons["id"], "gen": active_cons["gen"], "reason": "dashboard release"}), variant = "default", key = "sprint.act.release"))
        if retry_j != None:
            action_btns.append(ui.button("Retry", ui.action("sprint.retry_card", {"judge": retry_j["id"], "card": cid, "reason": "dashboard retry"}), variant = "default", key = "sprint.act.retry"))

        kv_rows = [
            {"label": "Card", "value": cid + " (" + selected.get("state", "") + ")"},
            {"label": "Head", "value": selected.get("head_sha", "") or "none"},
            {"label": "THE ONE THING LEFT", "value": selected.get("the_one_thing_left", "") or "none"},
            {"label": "PATHS-PROPOSED", "value": ", ".join([_safe_str(p) for p in _safe_list(selected.get("paths_proposed")) if type(p) == "string"]) or "none"},
        ]
        if receipt_j != None:
            kv_rows.append({"label": "Judge Receipt", "value": receipt_j.get("kind", "") + " [" + receipt_j.get("state", "") + "]: " + receipt_j.get("reason", "")})

        drawer = ui.scroll(
            ui.column([
                ui.row(action_btns, gap = 8, key = "sprint.drawer_actions"),
                ui.kv_list(kv_rows, compact = True, key = "sprint.drawer_kv"),
                ui.code_diff(cid + " diff", unified = diff_txt, language = "diff", key = "sprint.drawer_diff"),
            ], gap = 10, padding = 10),
            key = "sprint.drawer_scroll",
        )
    else:
        drawer = ui.empty_state("No Card Selected", "Select a card from the table to inspect diffs & receipts.", key = "sprint.drawer_empty")

    body = ui.column([
        top_bar,
        ui.grid(stream_cards, columns = min(3, max(1, len(stream_cards))), gap = 10, key = "sprint.streams_grid"),
        ui.section("Workers & Presence", ui.row(presence_nodes, gap = 12, key = "sprint.workers_row"), key = "sprint.workers_sec"),
        ui.split(cards_panel, drawer, direction = "horizontal", ratio = 0.56, key = "sprint.main_split"),
    ], gap = 10, padding = 14, key = "sprint.root")

    return ui.surface("sprint.dashboard", "Dashboard", icon = "activity", watches = DASHBOARD_WATCHES, commands = DASHBOARD_COMMANDS, root = body)

def _has_ctrl_dash(s):
    for ch in s.elems():
        if ch < " " or ch == "\u007f":
            return True
    return False

def dispatch_dashboard_action(command_id, args = {}, caller = "", now_ms = 0):
    if type(command_id) != "string" or type(args) != "dict" or type(caller) != "string" or _has_ctrl_dash(caller) or type(now_ms) != "int" or now_ms < 0:
        return {"ok": False, "code": "bad_request", "why": "invalid dashboard action argument types"}
    if command_id == "sprint.land":
        card = args.get("card", "")
        head = args.get("head", "")
        reason = args.get("reason", "dashboard land")
        if type(card) != "string" or type(head) != "string" or type(reason) != "string" or _has_ctrl_dash(card) or _has_ctrl_dash(head):
            return {"ok": False, "code": "bad_request", "why": "invalid sprint.land argument types"}
        return land_card(card, caller, True, head, reason, now_ms)
    if command_id == "sprint.release":
        cons = args.get("consumer", "")
        gen = args.get("gen", 0)
        reason = args.get("reason", "dashboard release")
        head = args.get("head", "")
        if type(cons) != "string" or type(gen) != "int" or type(reason) != "string" or type(head) != "string" or _has_ctrl_dash(cons) or _has_ctrl_dash(head):
            return {"ok": False, "code": "bad_request", "why": "invalid sprint.release argument types"}
        return release_consumer(caller, cons, gen, reason, head)
    if command_id == "sprint.hold":
        kind = args.get("kind", "card")
        target = args.get("target", "")
        reason = args.get("reason", "dashboard hold")
        if type(kind) != "string" or type(target) != "string" or type(reason) != "string" or _has_ctrl_dash(kind) or _has_ctrl_dash(target):
            return {"ok": False, "code": "bad_request", "why": "invalid sprint.hold argument types"}
        return hold_target(caller, kind, target, reason)
    if command_id == "sprint.retry_card":
        jid = args.get("judge", "")
        reason = args.get("reason", "dashboard retry")
        if type(jid) != "string" or type(reason) != "string" or _has_ctrl_dash(jid):
            return {"ok": False, "code": "bad_request", "why": "invalid sprint.retry_card argument types"}
        if jid:
            j_rec = store_get(KEY_JUDGE + jid)
            if not j_rec["exists"]:
                return {"ok": False, "code": "unknown_judgement", "why": "unknown judgement " + jid}
            jv = j_rec["value"]
            if not _is_retry_eligible_judge(jv):
                return {"ok": False, "code": "judgement_not_retry_eligible", "why": "judgement " + jid + " is closed or not retry-eligible"}
            if jv.get("kind") == "land-rate":
                sname = _safe_str(jv.get("stream"))
                if stream_active_count(sname) == 0:
                    return {"ok": False, "code": "post_done_retry_refused", "why": "refused land-rate retry after stream active=0"}
            return retry_judgement(caller, jid, reason)
        return {"ok": False, "code": "invalid_target", "why": "missing judge id for retry"}
    return {"ok": False, "code": "unknown_action", "why": "unknown dashboard action: " + command_id}

def test_sprint_dashboard_r239_and_post_done_guard():
    store_reset()
    b0 = "1111111111111111111111111111111111111111"
    h1 = "aaaa111111111111111111111111111111111111"
    store_cas_tx({}, {
        KEY_META: {"epoch": 1, "coordinator": "emma", "identity": {"name": "Emma", "email": "emma@example.com"}},
        KEY_STREAM + "s1": {"name": "s1", "mode": "auto", "done_emitted": False, "base_sha": b0},
        "sprint/metrics/s1": {"good_cards_per_hour": [8.0, 10.5, 12.0], "judge_pass_rate": [90.0, 95.0]},
        KEY_CARD + "c1": {"id": "c1", "stream": "s1", "state": "failed", "attempt": 1, "owner_seat": "w1", "head_sha": h1, "paths": ["game/views/ui_dsl.star"], "the_one_thing_left": "fix focus", "paths_proposed": ["game/views/workspace.star"], "read_ok": True, "gate_ok": False, "ci_ok": False},
        KEY_ROW + "emma": {"name": "emma", "role": "coordinator", "held": True, "online": True, "hand": []},
        KEY_ROW + "w1": {"name": "w1", "role": "worker", "held": False, "online": True, "hand": [], "pending_self_wake": True},
        KEY_ROW + "w2": {"name": "w2", "role": "worker", "held": False, "online": True, "hand": []},
        KEY_JUDGE + "j1": {"id": "j1", "card_id": "c1", "stream": "s1", "kind": "land-rate", "state": "open", "choices": ["retry"], "reason": "low rate", "retries": 0},
    })
    surf = build_sprint_dashboard("all", "", "c1", "--- a\n+++ b\n+ok")
    if surf["id"] != "sprint.dashboard":
        fail("expected sprint.dashboard id")
    # Verify R239: w1 has pending_self_wake -> cursor_pip MUST be pulse_blue (never grey!)
    workers_row = surf["root"]["children"][2]["children"][0]["children"]
    pips_by_label = {}
    for wnode in workers_row:
        pip = wnode["children"][0]
        pips_by_label[pip["props"]["label"]] = pip["props"]["look"]
    if pips_by_label["w1"] != "pulse_blue":
        fail("R239 violated in sprint dashboard: w1 pending_self_wake must be pulse_blue, got " + str(pips_by_label))
    if pips_by_label["w2"] != "grey":
        fail("idle w2 expected grey")

    # Stream s1 has active=0 (only failed c1) -> sprint.retry_card on land-rate judge j1 MUST be refused!
    bad = dispatch_dashboard_action("sprint.retry_card", {"judge": "j1", "card": "c1"}, "emma", 1000)
    if bad["ok"] or bad["code"] != "post_done_retry_refused":
        fail("expected post_done_retry_refused when active=0, got " + str(bad))

def test_sprint_dashboard_empty_metrics():
    store_reset()
    b0 = "1111111111111111111111111111111111111111"
    store_cas_tx({}, {
        KEY_STREAM + "s_new": {"name": "s_new", "mode": "auto", "done_emitted": False, "base_sha": b0},
        KEY_STREAM + "s_empty": {"name": "s_empty", "mode": "auto", "done_emitted": False, "base_sha": b0},
        "sprint/metrics/s_empty": {"good_cards_per_hour": [], "judge_pass_rate": []},
    })
    surf = build_sprint_dashboard()
    grid_cards = surf["root"]["children"][1]["children"]
    for idx, sname in [(0, "s_empty"), (1, "s_new")]:
        sp_row = grid_cards[idx]["children"][0]["children"][2]["children"]
        gph_node = sp_row[0]
        jpr_node = sp_row[1]
        if gph_node["props"]["values"] != [] or gph_node["props"]["empty_text"] != "—":
            fail("expected empty gph sparkline for " + sname + ", got " + str(gph_node))
        if jpr_node["props"]["values"] != [] or jpr_node["props"]["empty_text"] != "—":
            fail("missing/empty judge_pass_rate must render [] with '—' (never [100.0]) for " + sname + ", got " + str(jpr_node))

def test_sprint_dashboard_watch_coverage():
    store_reset()
    surf = build_sprint_dashboard()
    for required in [
        KEY_META,
        "sprint/metrics/s1",
        "sprint/stream/s1",
        "sprint/streams/s1",
        "sprint/card/c1",
        "sprint/cards/c1",
        "sprint/consumer/cs1",
        "sprint/row/emma",
        "sprint/workers/w1",
        "sprint/judge/j1",
        "sprint/merge_queue/q1",
    ]:
        if not ui.surface_matches_watch(surf, required):
            fail("dashboard watches missing prefix for key: " + required)
    if ui.surface_matches_watch(surf, "fleet/machine/vision"):
        fail("dashboard watches must not match unrelated fleet prefix")

def test_sprint_dashboard_judge_drawer_filtering():
    store_reset()
    b0 = "1111111111111111111111111111111111111111"
    h1 = "aaaa111111111111111111111111111111111111"
    store_cas_tx({}, {
        KEY_META: {"epoch": 1, "coordinator": "emma", "identity": {"name": "Emma", "email": "emma@example.com"}},
        KEY_STREAM + "s1": {"name": "s1", "mode": "auto", "done_emitted": False, "base_sha": b0},
        KEY_CARD + "c_open": {"id": "c_open", "stream": "s1", "state": "held", "attempt": 2, "head_sha": h1, "paths": ["a.star"], "read_ok": True, "gate_ok": False, "ci_ok": False},
        KEY_CARD + "c_closed": {"id": "c_closed", "stream": "s1", "state": "failed", "attempt": 1, "head_sha": h1, "paths": ["b.star"], "read_ok": True, "gate_ok": False, "ci_ok": False},
        KEY_CARD + "c_nonretry": {"id": "c_nonretry", "stream": "s1", "state": "held", "attempt": 1, "head_sha": h1, "paths": ["c.star"], "read_ok": False, "gate_ok": False, "ci_ok": False},
        KEY_ROW + "emma": {"name": "emma", "role": "coordinator", "held": True, "online": True, "hand": []},
        KEY_JUDGE + "j0_closed": {"id": "j0_closed", "card_id": "c_open", "stream": "s1", "kind": "gate-red", "state": "closed", "choices": ["retry", "hold"], "reason": "historical"},
        KEY_JUDGE + "j1_nonretry": {"id": "j1_nonretry", "card_id": "c_open", "stream": "s1", "kind": "refuted", "state": "open", "choices": ["hold", "drop", "replace"], "reason": "not retryable"},
        KEY_JUDGE + "j2_open_retry": {"id": "j2_open_retry", "card_id": "c_open", "stream": "s1", "kind": "gate-red", "state": "open", "choices": ["retry", "hold", "drop"], "reason": "base red"},
        KEY_JUDGE + "j3_only_closed": {"id": "j3_only_closed", "card_id": "c_closed", "stream": "s1", "kind": "gate-red", "state": "closed", "choices": ["retry", "hold"], "reason": "resolved"},
        KEY_JUDGE + "j4_only_nonretry": {"id": "j4_only_nonretry", "card_id": "c_nonretry", "stream": "s1", "kind": "brief-defect", "state": "open", "choices": ["hold", "drop", "replace"], "reason": "bad brief"},
    })
    # 1. Closed historical + open non-retry + open retry-eligible -> Retry must target j2_open_retry
    surf_open = build_sprint_dashboard("all", "", "c_open", "diff")
    btns_open = surf_open["root"]["children"][3]["children"][1]["children"][0]["children"][0]["children"]
    retry_btns = [b for b in btns_open if b.get("key") == "sprint.act.retry"]
    if len(retry_btns) != 1 or retry_btns[0]["props"]["action"]["args"]["judge"] != "j2_open_retry":
        fail("expected Retry button targeting j2_open_retry, got " + str(retry_btns))

    # Closed or non-retryable judgements must be refused by dispatch_dashboard_action too
    bad_closed = dispatch_dashboard_action("sprint.retry_card", {"judge": "j0_closed", "card": "c_open"}, "emma", 100)
    if bad_closed["ok"] or bad_closed["code"] != "judgement_not_retry_eligible":
        fail("expected refusal when retrying closed judgement, got " + str(bad_closed))
    bad_nonretry = dispatch_dashboard_action("sprint.retry_card", {"judge": "j1_nonretry", "card": "c_open"}, "emma", 100)
    if bad_nonretry["ok"] or bad_nonretry["code"] != "judgement_not_retry_eligible":
        fail("expected refusal when retrying non-retry judgement, got " + str(bad_nonretry))

    # 2. Only closed receipt -> Retry button omitted completely
    surf_closed = build_sprint_dashboard("all", "", "c_closed", "diff")
    btns_closed = surf_closed["root"]["children"][3]["children"][1]["children"][0]["children"][0]["children"]
    if any([b.get("key") == "sprint.act.retry" for b in btns_closed]):
        fail("expected Retry button omitted when card has only closed receipts")

    # 3. Only open non-retryable receipt -> Retry button omitted completely
    surf_nonretry = build_sprint_dashboard("all", "", "c_nonretry", "diff")
    btns_nonretry = surf_nonretry["root"]["children"][3]["children"][1]["children"][0]["children"][0]["children"]
    if any([b.get("key") == "sprint.act.retry" for b in btns_nonretry]):
        fail("expected Retry button omitted when open receipt is not retry-eligible")

def test_sprint_dashboard_r246_knight_rider_and_clamp():
    store_reset()
    store_cas_tx({}, {
        KEY_ROW + "w_wide": {"name": "w_wide", "role": "worker", "held": False, "online": True, "open_turn": True, "child_agents": 20, "hand": []},
        KEY_ROW + "w_max": {"name": "w_max", "role": "worker", "held": False, "online": True, "open_turn": True, "child_agents": 999999, "hand": []},
    })
    surf = build_sprint_dashboard("all", "", "", "", 200.0)
    rows_ui = surf["root"]["children"][2]["children"][0]["children"]
    kr_max = rows_ui[0]["children"][1]
    kr_wide = rows_ui[1]["children"][1]
    if abs(kr_wide["props"]["max_width_fraction"] - (2.0 / 3.0)) > 1e-6 or kr_wide["props"]["wrap"] or not kr_wide["props"]["above"]:
        fail("R246 violated on sprint dashboard knight_rider: " + str(kr_wide["props"]))
    if kr_wide["props"]["lamps"] != 4 or kr_wide["props"]["overflow_count"] != 17 or kr_wide["children"][0]["props"]["label"] != "+17":
        fail("R246 expected 4 visible lamps and +17 overflow at row_width=200, got " + str(kr_wide))
    if kr_max["props"]["requested_lamps"] != 4097 or kr_max["props"]["lamps"] + kr_max["props"]["overflow_count"] != 4097:
        fail("Aurora 4096 child_agents clamp violated on dashboard: " + str(kr_max["props"]))

def test_sprint_dashboard_v1043_out_of_credits_trying():
    store_reset()
    store_cas_tx({}, {
        KEY_ROW + "w_try": {"name": "w_try", "role": "worker", "held": False, "online": True, "open_turn": True, "credits_out": True, "child_agents": 1, "hand": []},
        KEY_ROW + "w_rest": {"name": "w_rest", "role": "worker", "held": False, "online": True, "open_turn": False, "credits_out": True, "child_agents": 0, "hand": []},
    })
    surf = build_sprint_dashboard()
    rows_ui = surf["root"]["children"][2]["children"][0]["children"]
    pips = {wn["children"][0]["props"]["label"]: wn["children"][0]["props"]["look"] for wn in rows_ui}
    krs = {wn["children"][0]["props"]["label"]: wn["children"][1]["props"]["active"] for wn in rows_ui}
    if pips.get("w_try") != "pulse_blue" or not krs.get("w_try", False):
        fail("v1.0.43 TryingIsBlue failed for w_try: " + str(pips) + " " + str(krs))
    if pips.get("w_rest") != "none" or krs.get("w_rest", True):
        fail("v1.0.43 expected none/inactive for w_rest: " + str(pips) + " " + str(krs))


def test_sprint_dashboard_v1044_passive_waits_and_1025_fleet():
    store_reset()
    store_cas_tx({}, {
        KEY_ROW + "w_passive_out": {"name": "w_passive_out", "role": "worker", "held": False, "online": True, "open_turn": False, "credits_out": True, "pending_self_wake": True, "pending_nexus_own": True, "pending_ssh_job": True, "wake_retry_pending": True, "goal": "soak", "hand": []},
        KEY_ROW + "w_try_out": {"name": "w_try_out", "role": "worker", "held": False, "online": True, "open_turn": True, "credits_out": True, "pending_nexus_own": True, "child_agents": 1024, "hand": []},
    })
    surf = build_sprint_dashboard("all", "", "", "", 1200.0)
    rows_ui = surf["root"]["children"][2]["children"][0]["children"]
    pips = {wn["children"][0]["props"]["label"]: wn["children"][0]["props"]["look"] for wn in rows_ui}
    krs = {wn["children"][0]["props"]["label"]: wn["children"][1]["props"] for wn in rows_ui}
    if pips.get("w_passive_out") != "none" or krs["w_passive_out"]["active"]:
        fail("v1.0.44 passive wait must yield to Out of credits (none/inactive): " + str(pips) + " " + str(krs))
    if pips.get("w_try_out") != "pulse_blue" or not krs["w_try_out"]["active"]:
        fail("v1.0.44 TryingIsBlue failed for w_try_out: " + str(pips))
    if krs["w_try_out"]["requested_lamps"] != 1025 or krs["w_try_out"]["overflow_count"] <= 0 or krs["w_try_out"]["lamps"] + krs["w_try_out"]["overflow_count"] != 1025:
        fail("v1.0.44 1025 active lamps check failed: " + str(krs["w_try_out"]))

def test_sprint_dashboard_hostile_inputs():
    store_reset()
    store_cas_tx({}, {
        KEY_CARD + "c1": {"id": "c1", "stream": "s1", "state": "queued", "owner_seat": None, "paths": None, "paths_proposed": None},
        KEY_ROW + "w1": {"name": "w1", "role": "worker", "held": False, "online": True, "hand": None, "child_agents": "bad"},
    })
    surf = build_sprint_dashboard(["unhashable"], "c1", None, 123, "bad-width")
    if surf["id"] != "sprint.dashboard":
        fail("expected dashboard surface under hostile inputs")
    if dispatch_dashboard_action("sprint.land", "not-a-dict", "emma")["code"] != "bad_request":
        fail("expected bad_request for non-dict args")
    if dispatch_dashboard_action("sprint.retry_card", {"judge": 123}, "emma")["code"] != "bad_request":
        fail("expected bad_request for non-string judge")
    if dispatch_dashboard_action("sprint.land", {"card": "c1", "reason": None}, "emma")["code"] != "bad_request":
        fail("expected bad_request for None reason")
