"""Scripting Layer S3: Custom Mox Mail / Bluesky / Discord Triage View over A7 Records (pure Starlark)."""

load("scripts/views/ui_dsl.star", "ui")

MAIL_COMMANDS = [
    ui.command("a7.refresh", "Refresh Inbox & Feeds", "Command+R", "social", "a7.refresh"),
    ui.command("a7.mark_read", "Mark Selected Read", "", "social", "a7.mark_read"),
    ui.command("a7.reply", "Send Reply via Broker", "Command+Enter", "social", "a7.reply"),
]

_VALID_CHANNELS = ["mail", "bsky", "discord"]

def _collect_items(channel_filter = "all", unread_only = False, query = ""):
    q = str(query).strip().lower()
    items = []
    channels = _VALID_CHANNELS if channel_filter == "all" else ([channel_filter] if channel_filter in _VALID_CHANNELS else [])
    for ch in channels:
        for rec_item in store_prefix("a7/" + ch + "/"):
            v = dict(rec_item["value"])
            # Defense in depth: strip any accidental credential/secret keys from UI view state.
            safe = {
                "id": str(v.get("id", rec_item["key"])),
                "channel": ch,
                "from": str(v.get("from", v.get("author", ""))),
                "subject": str(v.get("subject", v.get("channel_name", ""))),
                "body": str(v.get("body", v.get("text", ""))),
                "unread": bool(v.get("unread", False)),
                "priority": int(v.get("priority", 0)),
                "ts": str(v.get("ts", "")),
                "reply_target": str(v.get("reply_target", v.get("uri", v.get("from", "")))),
            }
            if unread_only and not safe["unread"]:
                continue
            if q and q not in safe["from"].lower() and q not in safe["subject"].lower() and q not in safe["body"].lower():
                continue
            items.append(safe)
    return sorted(items, key = lambda m: (-1 if m["unread"] else 0, -m["priority"], m["ts"], m["id"]))

def build_mail_surface(channel_filter = "all", unread_only = False, search_query = "", selected_id = "", draft_body = ""):
    items = _collect_items(channel_filter, unread_only, search_query)
    selected = None
    for it in items:
        if it["id"] == selected_id:
            selected = it
            break
    if selected == None and items:
        selected = items[0]

    unread_count = len([i for i in items if i["unread"]])
    rows = [{
        "id": i["id"],
        "channel": i["channel"],
        "from": i["from"],
        "subject": i["subject"] if i["subject"] else i["body"][:48],
        "state": "unread" if i["unread"] else "read",
    } for i in items]

    bar = ui.toolbar([
        ui.segmented(["all", "mail", "bsky", "discord"], channel_filter, "a7.filter_channel", key = "mail.ch_seg"),
        ui.toggle("Unread (" + str(unread_count) + ")", unread_only, ui.action("a7.toggle_unread"), key = "mail.unread_tog"),
        ui.search_input(search_query, "Search inbox...", "a7.search", key = "mail.search"),
    ], [
        ui.button("Refresh", ui.action("a7.refresh"), key = "mail.refresh_btn"),
    ], key = "mail.toolbar")

    left = ui.scroll(
        ui.data_table(
            [{"id": "channel", "label": "Src"}, {"id": "from", "label": "From"}, {"id": "subject", "label": "Subject"}, {"id": "state", "label": "State"}],
            rows,
            row_height = 38,
            selected_id = selected["id"] if selected != None else "",
            on_select = ui.action("a7.select"),
            key = "mail.table",
        ),
        row_height = 38,
        total_rows = len(rows),
        viewport_rows = 14,
        key = "mail.scroll",
    )

    if selected != None:
        reply_act = ui.action("a7.reply", {
            "channel": selected["channel"],
            "id": selected["id"],
            "target": selected["reply_target"],
            "body": draft_body,
        })
        right = ui.column([
            ui.row([ui.badge(selected["channel"], "accent"), ui.badge("unread" if selected["unread"] else "read", "warning" if selected["unread"] else "muted")], gap = 6),
            ui.kv_list([
                {"label": "From", "value": selected["from"]},
                {"label": "Subject", "value": selected["subject"]},
                {"label": "Timestamp", "value": selected["ts"]},
            ], compact = True),
            ui.markdown(selected["body"], key = "mail.body_md"),
            ui.composer(draft_body, "Reply via A7 broker (" + selected["channel"] + ")...", submit_action = reply_act, hold_on_enter = False, key = "mail.composer"),
        ], gap = 10, padding = 12, key = "mail.detail")
    else:
        right = ui.empty_state("Inbox Clear", "No Mox Mail, Bluesky, or Discord items match your filter.", key = "mail.empty")

    body = ui.column([bar, ui.split(left, right, direction = "horizontal", ratio = 0.48, key = "mail.split")], gap = 10, padding = 16, key = "mail.root")
    return ui.surface("mail.app", "Inbox", icon = "mail", watches = ["a7/mail/", "a7/bsky/", "a7/discord/"], commands = MAIL_COMMANDS, root = body)

def test_mail_app_triage_and_redaction():
    store_reset()
    store_cas_tx({}, {
        "a7/mail/m1": {"id": "m1", "from": "glenn@example.com", "subject": "UI spec unlocked", "body": "Ship S3+S9", "unread": True, "priority": 10, "ts": "2026-12-06T18:40:00Z", "secret_token": "MUST_NOT_LEAK"},
        "a7/bsky/b1": {"id": "b1", "author": "rowan.bsky", "text": "v2 build green", "unread": False, "priority": 2, "ts": "2026-12-06T18:00:00Z", "uri": "at://did:plc:1/app.bsky.feed.post/1"},
        "a7/discord/d1": {"id": "d1", "from": "stella", "channel_name": "#core", "body": "check #1082", "unread": True, "priority": 5, "ts": "2026-12-06T18:30:00Z"},
    })
    surf = build_mail_surface("all", False, "", "m1", "On it!")
    s_str = str(surf)
    if "MUST_NOT_LEAK" in s_str:
        fail("A7 secret field must never surface in Starlark mail view")
    split_node = surf["root"]["children"][1]
    tbl = split_node["children"][0]["children"][0]
    if len(tbl["props"]["rows"]) != 3:
        fail("expected 3 triage rows across mail/bsky/discord")
    unread_surf = build_mail_surface("all", True)
    unread_rows = unread_surf["root"]["children"][1]["children"][0]["children"][0]["props"]["rows"]
    if len(unread_rows) != 2:
        fail("expected 2 unread rows")
