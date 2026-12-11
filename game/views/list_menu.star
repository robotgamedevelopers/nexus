"""Game Layer S3 (t-v2-one-list-menu): One canonical anchored list menu (session, account, phone list) with click & hold gesture modes."""

MENU_LIGHTS = ["idle", "busy", "down"]
MENU_MODES = ["click", "hold"]
MENU_PLACEMENTS = ["anchored", "centred"]

def menu_row(id, label, light = "idle", mark = "", action = "", disabled = False):
    """Build one canonical list-menu row: {id, label, light: idle|busy|down, mark, action, disabled}."""
    norm_light = light if light in MENU_LIGHTS else "idle"
    return {
        "id": str(id),
        "label": str(label),
        "light": norm_light,
        "mark": str(mark),
        "action": str(action),
        "disabled": bool(disabled),
    }

def make_list_menu(menu_id, rows, placement = "anchored", mode = "click", selected_index = 0):
    """Build the single canonical list_menu descriptor shared by session, account, and phone list menus."""
    norm_place = placement if placement in MENU_PLACEMENTS else "anchored"
    norm_mode = mode if mode in MENU_MODES else "click"
    idx = selected_index
    if len(rows) == 0:
        idx = -1
    else:
        if idx < 0 or idx >= len(rows):
            idx = 0
        if rows[idx].get("disabled", False):
            idx = _step_enabled_index(rows, idx, 1)
    return {
        "kind": "list_menu",
        "menu_id": str(menu_id),
        "placement": norm_place,
        "mode": norm_mode,
        "open": True,
        "selected_index": idx,
        "rows": rows,
    }

def build_session_menu(sessions, active_session_id = "", mode = "click"):
    """Declare the session dropdown menu through the one list_menu shape."""
    rows = []
    sel = 0
    for i, s in enumerate(sessions):
        sid = str(s.get("id", ""))
        label = str(s.get("label", sid))
        light = str(s.get("light", "idle"))
        is_active = sid == str(active_session_id)
        if is_active:
            sel = i
        rows.append(menu_row(sid, label, light, "check" if is_active else "", "session.select:" + sid))
    return make_list_menu("session", rows, "anchored", mode, sel)

def build_account_menu(accounts, active_account = "", mode = "click"):
    """Declare the account selector menu through the one list_menu shape."""
    rows = []
    sel = 0
    for i, a in enumerate(accounts):
        aid = str(a.get("id", ""))
        label = str(a.get("label", aid))
        light = str(a.get("light", "idle"))
        is_active = aid == str(active_account)
        if is_active:
            sel = i
        rows.append(menu_row(aid, label, light, "check" if is_active else "", "account.select:" + aid))
    return make_list_menu("account", rows, "anchored", mode, sel)

def build_phone_list_menu(tabs, active_tab_id = "", mode = "hold"):
    """Declare the phone tab list menu through the one list_menu shape (centred, hold-gesture default)."""
    rows = []
    sel = 0
    for i, t in enumerate(tabs):
        tid = str(t.get("id", ""))
        label = str(t.get("label", tid))
        light = str(t.get("light", "idle"))
        is_active = tid == str(active_tab_id)
        if is_active:
            sel = i
        rows.append(menu_row(tid, label, light, "dot" if is_active else "", "tab.select:" + tid))
    return make_list_menu("phone_list", rows, "centred", mode, sel)

def _step_enabled_index(rows, cur, delta):
    n = len(rows)
    if n == 0:
        return -1
    start = cur
    if start < 0 or start >= n:
        start = n - 1 if delta > 0 else 0
    for step in range(1, n + 1):
        cand = (start + delta * step) % n
        if not rows[cand].get("disabled", False):
            return cand
    return -1

def step_list_menu(state, event):
    """Deterministic reducer for both click-mode (arrows + enter/escape) and hold-mode (hover + lift)."""
    if not state.get("open", False):
        return {"state": state, "chosen_action": "", "closed": True}
    rows = state.get("rows", [])
    mode = state.get("mode", "click")
    cur = state.get("selected_index", 0)
    ev_type = event.get("type", "")

    if ev_type == "menu.close" or ev_type == "cancel":
        next_st = dict(state)
        next_st["open"] = False
        return {"state": next_st, "chosen_action": "", "closed": True}

    if ev_type == "menu.prev":
        next_st = dict(state)
        next_st["selected_index"] = _step_enabled_index(rows, cur, -1)
        return {"state": next_st, "chosen_action": "", "closed": False}

    if ev_type == "menu.next":
        next_st = dict(state)
        next_st["selected_index"] = _step_enabled_index(rows, cur, 1)
        return {"state": next_st, "chosen_action": "", "closed": False}

    if ev_type == "hover":
        idx = event.get("index", -1)
        next_st = dict(state)
        if idx >= 0 and idx < len(rows) and not rows[idx].get("disabled", False):
            next_st["selected_index"] = idx
        else:
            next_st["selected_index"] = -1
        return {"state": next_st, "chosen_action": "", "closed": False}

    if ev_type == "menu.select" or (mode == "hold" and ev_type == "lift"):
        next_st = dict(state)
        next_st["open"] = False
        if cur >= 0 and cur < len(rows) and not rows[cur].get("disabled", False):
            return {"state": next_st, "chosen_action": rows[cur]["action"], "closed": True}
        return {"state": next_st, "chosen_action": "", "closed": True}

    return {"state": state, "chosen_action": "", "closed": False}

def test_list_menu():
    sm = build_session_menu([
        {"id": "s1", "label": "Main", "light": "idle"},
        {"id": "s2", "label": "Worker", "light": "busy"},
    ], "s1")
    if sm["placement"] != "anchored" or sm["mode"] != "click" or sm["selected_index"] != 0:
        fail("unexpected session menu defaults")
    r1 = step_list_menu(sm, {"type": "menu.next"})
    r2 = step_list_menu(r1["state"], {"type": "menu.select"})
    if not r2["closed"] or r2["chosen_action"] != "session.select:s2":
        fail("click-mode select failed")

    pm = build_phone_list_menu([
        {"id": "t1", "label": "Alpha", "light": "idle"},
        {"id": "t2", "label": "Beta", "light": "down"},
    ], "t1")
    if pm["placement"] != "centred" or pm["mode"] != "hold":
        fail("unexpected phone list menu defaults")
    h1 = step_list_menu(pm, {"type": "hover", "index": 1})
    h2 = step_list_menu(h1["state"], {"type": "lift"})
    if not h2["closed"] or h2["chosen_action"] != "tab.select:t2":
        fail("hold-mode lift select failed")
    h_out = step_list_menu(pm, {"type": "hover", "index": -1})
    h_prev = step_list_menu(h_out["state"], {"type": "menu.prev"})
    if h_prev["state"]["selected_index"] != 1:
        fail("menu.prev after outside hover must land on last enabled row")
    all_dis = make_list_menu("empty", [menu_row("d1", "Off", disabled = True)])
    if all_dis["selected_index"] != -1:
        fail("all-disabled menu must have selected_index == -1")
    d_sel = step_list_menu(all_dis, {"type": "menu.select"})
    if d_sel["chosen_action"] != "":
        fail("selecting all-disabled menu must return empty action")
