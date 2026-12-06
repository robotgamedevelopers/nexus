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

_STATE_GROUPS = {
    "all": [],
    "active": ["waiting", "queued", "working"],
    "review": ["reading", "judging"],
    "merge_queue": ["ready_to_land", "landing"],
    "landed": ["landed"],
    "failed": ["failed", "held", "dropped"],
}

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
    has_work = len(row.get("hand", [])) > 0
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

def build_sprint_dashboard(state_filter = "all", search_query = "", selected_card_id = "", diff_preview = ""):
    streams = sorted(_read_multi([KEY_STREAM, "sprint/streams/"]), key = lambda s: s.get("name", ""))
    cards = sorted(_read_multi([KEY_CARD, "sprint/cards/"]), key = lambda c: (c.get("stream", ""), c.get("id", "")))
    consumers = _read_multi([KEY_CONSUMER])
    rows = sorted(_read_multi([KEY_ROW, "sprint/workers/"]), key = lambda r: r.get("name", ""))
    judges = _read_multi([KEY_JUDGE])
    mq_items = _read_multi(["sprint/merge_queue/"])

    meta_rec = store_get(KEY_META)
    meta = meta_rec["value"] if meta_rec["exists"] else {}
    coord_name = meta.get("coordinator", "")

    # Stream telemetry meters + sparklines
    stream_cards = []
    for st in streams:
        sname = st.get("name", "")
        scards = [c for c in cards if c.get("stream") == sname]
        landed_n = len([c for c in scards if c.get("state") == "landed"])
        failed_n = len([c for c in scards if c.get("state") == "failed"])
        active_n = len([c for c in scards if c.get("state") in ACTIVE_CARD_STATES])
        m_rec = store_get("sprint/metrics/" + sname)
        metrics = m_rec["value"] if m_rec["exists"] else {}
        gph = metrics.get("good_cards_per_hour", [0.0])
        jpr = metrics.get("judge_pass_rate", [100.0])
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
                    ui.sparkline(gph, label = "good_cards/hr", tone = "accent", key = "sprint.gph." + sname),
                    ui.sparkline(jpr, label = "judge_pass_%", tone = "success", min_value = 0, max_value = 100, key = "sprint.jpr." + sname),
                ], gap = 10),
            ], gap = 6),
            key = "sprint.stream." + sname,
        ))
    if not stream_cards:
        stream_cards.append(ui.empty_state("No active sprint streams", "Add a stream via nexus_sprint stream add."))

    # Worker & coordinator presence strip (R239 + Knight Rider)
    presence_nodes = []
    coord_banner = "unhooked"
    for r in rows:
        p_inp = _worker_pip_inputs(r, consumers)
        pip = ui.cursor_pip(p_inp, label = r.get("name", ""), key = "sprint.pip." + r.get("name", ""))
        lamps = 1 + int(r.get("child_agents", 0))
        kr = ui.knight_rider(lamps = lamps, active = pip["props"]["look"] == "pulse_blue", label = r.get("role", "none"), key = "sprint.kr." + r.get("name", ""))
        presence_nodes.append(ui.row([pip, kr, ui.badge(r.get("role", "none"), "accent" if r.get("role") == "coordinator" else "neutral")], gap = 6, key = "sprint.worker." + r.get("name", "")))
        if r.get("name") == coord_name or r.get("role") == "coordinator":
            coord_banner = "coordinator=" + r.get("name", "") + " held=" + str(bool(r.get("held", False))) + " hand=" + str(len(r.get("hand", [])))

    # Filterable card table
    allowed_states = _STATE_GROUPS.get(state_filter, [])
    q = str(search_query).strip().lower()
    filtered_cards = []
    for c in cards:
        if allowed_states and c.get("state") not in allowed_states:
            continue
        if q and q not in c.get("id", "").lower() and q not in c.get("stream", "").lower() and q not in c.get("owner_seat", "").lower():
            continue
        filtered_cards.append(c)

    selected = None
    for c in filtered_cards:
        if c.get("id") == selected_card_id:
            selected = c
            break
    if selected == None and filtered_cards:
        selected = filtered_cards[0]

    tbl_rows = [{
        "id": c["id"],
        "stream": c.get("stream", ""),
        "state": c.get("state", ""),
        "attempt": str(c.get("attempt", 1)),
        "owner": c.get("owner_seat", ""),
        "gates": ("R" if c.get("read_ok", False) else "-") + ("G" if c.get("gate_ok", False) else "-") + ("C" if c.get("ci_ok", False) else "-"),
        "head": str(c.get("head_sha", ""))[:8],
    } for c in filtered_cards]

    top_bar = ui.toolbar([
        ui.segmented(["all", "active", "review", "merge_queue", "landed", "failed"], state_filter, "sprint.filter_state", key = "sprint.state_seg"),
        ui.search_input(search_query, "Filter cards...", "sprint.search", key = "sprint.search"),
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
        cid = selected["id"]
        rel_judges = [j for j in judges if j.get("card_id") == cid]
        open_j = rel_judges[0] if rel_judges else None
        active_cons = None
        for cs in consumers:
            if cs.get("card_id") == cid and cs.get("state") in ["dealt", "taken"]:
                active_cons = cs
                break
        diff_txt = diff_preview if diff_preview else ("\n".join(["+ " + p for p in selected.get("paths", [])]))
        action_btns = [
            ui.button("Land", ui.action("sprint.land", {"card": cid, "head": selected.get("head_sha", ""), "reason": "dashboard land"}), variant = "primary", disabled = selected.get("state") != "ready_to_land", key = "sprint.act.land"),
            ui.button("Hold", ui.action("sprint.hold", {"kind": "card", "target": cid, "reason": "dashboard hold"}), variant = "default", key = "sprint.act.hold"),
        ]
        if active_cons != None:
            action_btns.append(ui.button("Release", ui.action("sprint.release", {"consumer": active_cons["id"], "gen": active_cons["gen"], "reason": "dashboard release"}), variant = "default", key = "sprint.act.release"))
        if open_j != None:
            action_btns.append(ui.button("Retry", ui.action("sprint.retry_card", {"judge": open_j["id"], "card": cid, "reason": "dashboard retry"}), variant = "default", key = "sprint.act.retry"))

        kv_rows = [
            {"label": "Card", "value": cid + " (" + selected.get("state", "") + ")"},
            {"label": "Head", "value": selected.get("head_sha", "") or "none"},
            {"label": "THE ONE THING LEFT", "value": selected.get("the_one_thing_left", "") or "none"},
            {"label": "PATHS-PROPOSED", "value": ", ".join(selected.get("paths_proposed", [])) or "none"},
        ]
        if open_j != None:
            kv_rows.append({"label": "Judge Receipt", "value": open_j.get("kind", "") + " [" + open_j.get("state", "") + "]: " + open_j.get("reason", "")})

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

    return ui.surface("sprint.dashboard", "Dashboard", icon = "activity", watches = ["sprint/stream/", "sprint/card/", "sprint/consumer/", "sprint/row/", "sprint/judge/", "sprint/merge_queue/"], commands = DASHBOARD_COMMANDS, root = body)

def dispatch_dashboard_action(command_id, args = {}, caller = "", now_ms = 0):
    if command_id == "sprint.land":
        return land_card(args.get("card", ""), caller, True, args.get("head", ""), args.get("reason", "dashboard land"), now_ms)
    if command_id == "sprint.release":
        return release_consumer(caller, args.get("consumer", ""), args.get("gen", 0), args.get("reason", "dashboard release"), args.get("head", ""))
    if command_id == "sprint.hold":
        return hold_target(caller, args.get("kind", "card"), args.get("target", ""), args.get("reason", "dashboard hold"))
    if command_id == "sprint.retry_card":
        jid = args.get("judge", "")
        if jid:
            j_rec = store_get(KEY_JUDGE + jid)
            if j_rec["exists"] and j_rec["value"].get("kind") == "land-rate":
                sname = j_rec["value"].get("stream", "")
                if stream_active_count(sname) == 0:
                    return {"ok": False, "code": "post_done_retry_refused", "why": "refused land-rate retry after stream active=0"}
            return retry_judgement(caller, jid, args.get("reason", "dashboard retry"))
        return {"ok": False, "code": "invalid_target", "why": "missing judge id for retry"}
    return {"ok": False, "code": "unknown_action", "why": "unknown dashboard action: " + str(command_id)}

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
