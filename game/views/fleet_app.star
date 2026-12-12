"""Game Layer S3: Custom Fleet Dashboard App Surface over S5/S6 Records (pure Starlark, zero C++ changes)."""

load("game/views/ui_dsl.star", "ui")

FLEET_COMMANDS = [
    ui.command("fleet.check", "Run Fleet Health Check", "Command+Shift+K", "fleet", "fleet.check"),
    ui.command("fleet.teardown_expired", "Teardown Expired Rented Nodes", "", "fleet", "fleet.teardown_expired"),
    ui.command("fleet.service_restart", "Restart Selected Service", "", "fleet", "fleet.service_restart"),
]

def _read_kind(kind):
    out = []
    for pfx in ["fleet/" + kind + "/", kind + "/"]:
        for item in store_prefix(pfx):
            if type(item.get("value")) != "dict":
                continue
            rec = dict(item["value"])
            if "name" not in rec:
                rec["name"] = item["key"][len(pfx):]
            out.append(rec)
    return sorted(out, key = lambda r: r.get("name", ""))

def _parse_hourly_cost(price_str):
    s = str(price_str).strip()
    if not s:
        return 0.0
    if s.startswith("-"):
        return 0.0
    if s.startswith("$"):
        s = s[1:]
    if s.startswith("-"):
        return 0.0
    for sep in ["/", " "]:
        if sep in s:
            s = s.split(sep, 1)[0]
    digits = ""
    dot_seen = False
    for i in range(len(s)):
        ch = s[i]
        if ch >= "0" and ch <= "9":
            if len(digits) < 12:
                digits += ch
        elif ch == "." and not dot_seen:
            digits += ch
            dot_seen = True
    if not digits or digits == ".":
        return 0.0
    v = float(digits)
    return v if (str(v) not in ["nan", "-nan", "inf", "-inf"] and v >= 0.0 and v < 1e9) else 0.0

def build_fleet_surface(filter_query = "", kind_filter = "all", now_iso = "2026-12-06T19:00:00Z", selected_name = ""):
    machines = _read_kind("machine")
    services = _read_kind("service")
    friends = _read_kind("friend")
    rented = _read_kind("rented")

    q = str(filter_query).strip().lower()
    online_machines = len([m for m in machines if m.get("online", True)])
    enabled_services = len([s for s in services if s.get("enabled", True)])
    active_friends = len([f for f in friends if f.get("enabled", True)])

    total_hourly = 0.0
    expired_rented = []
    for r in rented:
        total_hourly += _parse_hourly_cost(r.get("price", ""))
        ret = str(r.get("return_by", ""))
        if ret and now_iso and ret <= now_iso:
            expired_rented.append(r.get("name", ""))

    # R239 friend status strip
    friend_pips = []
    for f in friends[:12]:
        look_inp = {
            "open_turn": bool(f.get("working", False)),
            "queued_wakeable_bus": bool(f.get("queued_bus", False)),
            "pending_ssh_job": bool(f.get("ssh_running", False)),
            "held": not bool(f.get("enabled", True)),
        }
        friend_pips.append(ui.cursor_pip(look_inp, label = f.get("name", "?"), key = "fleet.pip." + f.get("name", "x")))

    summary_cards = ui.grid([
        ui.card("Machines", ui.column([
            ui.meter(online_machines, max(1, len(machines)), label = str(online_machines) + "/" + str(len(machines)) + " online", tone = "success", key = "fleet.m_meter"),
            ui.kv_list([{"label": "Services", "value": str(enabled_services) + "/" + str(len(services))}]),
        ]), key = "fleet.card.machines"),
        ui.card("Rented & Spend", ui.column([
            ui.kv_list([
                {"label": "Active Rented", "value": str(len(rented))},
                {"label": "Est Hourly", "value": "$" + str(int(total_hourly * 100.0 + 0.5) / 100.0) + "/hr"},
                {"label": "Overdue Return", "value": str(len(expired_rented)), "tone": "danger" if expired_rented else "success"},
            ]),
            ui.button(
                "Teardown Expired (" + str(len(expired_rented)) + ")",
                ui.action("fleet.teardown_expired", {"targets": expired_rented}, confirm = {"title": "Teardown rented nodes", "body": "Terminate overdue rented hosts?", "danger": True}),
                variant = "primary" if expired_rented else "default",
                disabled = len(expired_rented) == 0,
                key = "fleet.teardown_btn",
            ),
        ]), key = "fleet.card.rented"),
    ], columns = 2, gap = 12, key = "fleet.summary_grid")

    rows = []
    if kind_filter in ["all", "machines"]:
        for m in machines:
            if not q or q in m["name"].lower() or q in ",".join(m.get("roles", [])).lower():
                rows.append({"id": "machine:" + m["name"], "kind": "machine", "name": m["name"], "detail": m.get("address", ""), "status": "online" if m.get("online", True) else "offline"})
    if kind_filter in ["all", "services"]:
        for s in services:
            if not q or q in s["name"].lower() or q in s.get("machine", "").lower():
                rows.append({"id": "service:" + s["name"], "kind": "service", "name": s["name"], "detail": s.get("machine", ""), "status": "enabled" if s.get("enabled", True) else "disabled"})
    if kind_filter in ["all", "rented"]:
        for r in rented:
            if not q or q in r["name"].lower() or q in r.get("purpose", "").lower():
                st = "overdue" if r["name"] in expired_rented else "active"
                rows.append({"id": "rented:" + r["name"], "kind": "rented", "name": r["name"], "detail": r.get("price", "") + " return " + r.get("return_by", ""), "status": st})
    if kind_filter in ["all", "friends"]:
        for f in friends:
            if not q or q in f["name"].lower() or q in f.get("model", "").lower():
                rows.append({"id": "friend:" + f["name"], "kind": "friend", "name": f["name"], "detail": f.get("harness", "") + " / " + f.get("model", ""), "status": "active" if f.get("enabled", True) else "held"})

    top_bar = ui.toolbar([
        ui.segmented(["all", "machines", "services", "rented", "friends"], kind_filter, "fleet.filter_kind", key = "fleet.kind_seg"),
        ui.search_input(filter_query, "Filter fleet...", "fleet.search", key = "fleet.search"),
    ], [
        ui.button("Fleet Check", ui.action("fleet.check"), variant = "default", key = "fleet.check_btn"),
    ], key = "fleet.toolbar")

    table = ui.scroll(
        ui.data_table(
            [{"id": "kind", "label": "Kind"}, {"id": "name", "label": "Name"}, {"id": "detail", "label": "Detail"}, {"id": "status", "label": "Status"}],
            rows,
            row_height = 36,
            selected_id = selected_name,
            on_select = ui.action("fleet.select"),
            key = "fleet.table",
        ),
        row_height = 36,
        total_rows = len(rows),
        viewport_rows = 12,
        key = "fleet.scroll",
    )

    body = ui.column([
        top_bar,
        summary_cards,
        ui.section("Friends (" + str(active_friends) + ")", ui.row(friend_pips, gap = 10, key = "fleet.pips"), key = "fleet.friends_sec"),
        table,
    ], gap = 12, padding = 16, key = "fleet.root")

    return ui.surface("fleet.app", "Fleet", icon = "server", watches = ["fleet/", "machine/", "service/", "friend/", "rented/"], commands = FLEET_COMMANDS, root = body)

def test_fleet_app_surface_builds_and_flags_overdue():
    store_reset()
    store_cas_tx({}, {
        "fleet/machine/vision": {"name": "vision", "address": "10.0.0.2", "roles": ["bench", "runner"], "online": True},
        "fleet/service/bus": {"name": "bus", "machine": "studio", "enabled": True},
        "fleet/friend/emma": {"name": "emma", "harness": "antigravity", "model": "gemini-4-carbon", "working": True, "enabled": True},
        "fleet/rented/spot-1": {"name": "spot-1", "price": "$1.80/hr", "return_by": "2026-12-06T12:00:00Z", "purpose": "ci"},
    })
    surf = build_fleet_surface("", "all", "2026-12-06T19:00:00Z")
    if surf["id"] != "fleet.app":
        fail("unexpected fleet surface id")
    grid_cards = surf["root"]["children"][1]["children"]
    rented_kv = grid_cards[1]["children"][0]["children"][0]["props"]["rows"]
    if rented_kv[2]["value"] != "1":
        fail("expected 1 overdue rented node, got " + str(rented_kv))
    pip = surf["root"]["children"][2]["children"][0]["children"][0]
    if pip["props"]["look"] != "pulse_blue":
        fail("working friend must show pulse_blue")

def test_fleet_app_handles_negative_huge_prices_and_non_dict_records():
    store_reset()
    store_cas_tx({}, {
        "fleet/machine/bad": "not-a-dict",
        "fleet/rented/neg": {"name": "neg", "price": "-$9.99/hr", "return_by": "2099-01-01T00:00:00Z"},
        "fleet/rented/huge": {"name": "huge", "price": "$" + ("9" * 400) + "/hr", "return_by": "2099-01-01T00:00:00Z"},
    })
    if _parse_hourly_cost("-$9.99/hr") != 0.0:
        fail("negative price must parse as 0.0")
    surf = build_fleet_surface("", "all", "2026-12-06T19:00:00Z")
    if surf["id"] != "fleet.app":
        fail("fleet surface should survive malformed records and huge prices")
