"""AI tab session decisions and per-session view state."""

def session_short_name(text):
    for line in text.split("\n"):
        name = line.strip(" \t\r")
        if name:
            return name[:48] + "…" if len(name) > 48 else name
    return ""

def session_label(info, words):
    opening = words.get("opening", "")
    for key in ["name", "harness_name", "prompt_name"]:
        value = info.get(key, "")
        if value and (key != "prompt_name" or value != session_short_name(opening)):
            return value
    first = info.get("first", 0) == 0
    for entry in info.get("entries", []):
        if entry["kind"] != "person":
            continue
        text = entry["text"]
        skip = first and opening and text == opening
        first = False
        if not skip:
            label = session_short_name(text)
            if label and not label.startswith("/"):
                return label
    return words["unnamed"]

def session_rows(sessions, ai, shown, words):
    if not ai or ai == "@primary":
        return []
    labels = {s["id"]: session_label(s, words) for s in sessions if s.get("ai", ai) == ai}
    return [{"id": i, "label": labels[i], "shown": i == shown} for i in sorted(labels.keys(), reverse = True)]

def new_session(sessions, ai, shown, awaiting):
    if ai == "@primary":
        return {"ok": False, "why": "The primary conversation is one session."}
    if not shown or not ai:
        return {"ok": False, "why": "This tab shows no session to make another of yet."}
    if awaiting:
        return {"ok": False, "why": ""}
    if len(sessions) >= 16:
        return {"ok": False, "why": "nexus keeps at most 16 sessions open; close one first."}
    mark = max([shown] + [s["id"] for s in sessions if s.get("ai", ai) == ai])
    return {"ok": True, "mark": mark, "create": {"session": shown, "ai": ai}}

def archives_without_asking(view, opening):
    if view.get("clean"):
        return True
    if view.get("first", 0):
        return False
    # Older servers kept the automatic opening as a person prompt.
    for entry in view.get("entries", []):
        if entry and entry["kind"] in ["notice", "ai", "tool"]:
            continue
        if not entry or entry["kind"] != "person" or not opening or entry["text"] != opening:
            return False
        opening = ""
    queue = view.get("queue", [])
    return not queue or (bool(opening) and queue == [opening])

def close_session_key(ctx):
    if not ctx["lit"] and ctx["new_page"]:
        return {"do": "close_new_page"}
    target = ctx["lit"] or ctx["shown"]
    last = ctx["live"] < 2
    if last and ctx["key"] and (not ctx["live"] or ctx["closable"]):
        return {"do": "close_tab"}
    if not last and not target:
        return {"do": "problem", "text": "This tab shows no session that can be archived."}
    clean = (ctx["archive_clean_session_without_asking"] and target and ctx["session_clean"]
             and not ctx["draft"] and not ctx["held"] and not ctx["queue"])
    action = "clear" if last else "archive"
    if not ctx["key"] or clean:
        return {"do": "close" if not ctx["key"] and not last else action, "session": target}
    title = ("Clear " if last else "Archive ") + (ctx["label"] or ctx["unnamed"]) + "?"
    return {"do": "ask", "session": target, "modal": action + "_session", "title": title}

def session_menu_key(menu, key, row_count, shown_row, wrap):
    result = {"open": False, "lit": None, "chosen": None, "passed": None, "archive_lit": None}
    active = menu["open"]
    lit = menu["lit"] if active else shown_row
    if key in ["command_n", "command_w"]:
        result["passed"] = "new_session" if key == "command_n" else "archive_session"
        if active and key == "command_w":
            result["archive_lit"] = lit
    elif row_count and (key in ["command_up", "command_down"] or (active and key in ["up", "down"])):
        step = 1 if key in ["command_down", "down"] else -1
        pos = (0 if step > 0 else row_count - 1) if lit == None else lit + step
        result["lit"] = pos % row_count if wrap else max(0, min(row_count - 1, pos))
        result["open"] = True
    elif active and key in ["enter", "command_enter"]:
        result["chosen"] = lit
    elif active and row_count and key not in ["escape", "command_escape"]:
        result["open"] = True
        result["lit"] = lit
    return result

def _empty_output():
    return {"scroll": "end", "find_open": False, "find_query": ""}

def _select(state, target):
    state["shown"] = target
    state["page"] = "session"
    state["output"] = dict(state["outputs"].get(str(target), _empty_output()))

def _close(state, target, words, effects):
    sessions = state["sessions"]
    sid = target or state["shown"]
    selected = {}
    for item in sessions:
        if item["id"] == sid:
            selected = item
    decision = close_session_key({
        "lit": target, "shown": state["shown"], "live": len(sessions), "key": True,
        "new_page": state["page"] == "new", "draft": state.get("draft", ""),
        "queue": state.get("queue", []), "held": state.get("held", ""),
        "closable": state.get("closable", False), "label": selected.get("label", ""),
        "unnamed": words["unnamed"], "session_clean": selected.get("clean", False),
        "archive_clean_session_without_asking": state["ui_flags"].get("archive_clean_session_without_asking", True),
    })
    action = decision["do"]
    if action == "ask":
        state["modal"] = {"kind": decision["modal"], "title": decision["title"], "session": sid}
    elif action == "problem":
        state["problem"] = decision["text"]
    elif action == "close_new_page":
        state["awaiting"] = 0
        _select(state, state["shown"])
    else:
        effects.append({"send": action, "session": sid})
        if action == "archive":
            state["archived"] = state["archived"] + [sid]
            state["sessions"] = [s for s in sessions if s["id"] != sid]
            state["outputs"].pop(str(sid), None)
            if sid == state["shown"]:
                _select(state, state["sessions"][0]["id"])

_MENU_KEYS = {
    "Command+ArrowDown": "command_down", "Command+ArrowUp": "command_up",
    "ArrowDown": "down", "ArrowUp": "up", "Command+Enter": "command_enter",
    "Enter": "enter", "Escape": "escape", "Command+Escape": "command_escape",
    "Command+W": "command_w", "Command+N": "command_n",
}

def _key(state, chord, words, effects):
    if state["modal"]:
        if chord == "Escape":
            state["modal"] = None
        return
    ids = [s["id"] for s in state["sessions"]]
    shown = state["shown"]
    pos = ids.index(shown) if shown in ids else None
    menu = session_menu_key(state["menu"], _MENU_KEYS.get(chord, "other"), len(ids), pos,
                            state["ui_flags"].get("session_menu_wrap_sessions", True))
    state["menu"] = {"open": menu["open"], "lit": menu["lit"]}
    if menu["chosen"] != None:
        _select(state, ids[menu["chosen"]])
    elif menu["passed"] == "new_session":
        request = new_session(state["sessions"], state["ai"], shown, state["awaiting"])
        state["problem"] = request.get("why", "")
        if request["ok"]:
            state["awaiting"] = request["mark"]
            state["page"] = "new"
            state["output"] = _empty_output()
            effects.append(dict(request["create"], send = "create"))
    elif menu["passed"] == "archive_session":
        lit = menu["archive_lit"]
        _close(state, ids[lit] if lit != None else 0, words, effects)

def _typed(item, text, effects):
    sid = item["id"]
    parts = text.split()
    if parts and parts[0] == "/name":
        value = text.strip()[5:].strip()
        if value:
            item["name"] = "" if value == "clear" else value
            effects.append({"op": "name", "session": sid, "text": item["name"]})
        else:
            name = item["label"]
            for char in ["\\", "`", "*", "_", "[", "]", "<", ">"]:
                name = name.replace(char, "\\" + char)
            effects.append({"op": "notice", "session": sid, "text": "**Name**\n" + name})
    elif text:
        effects.append({"send": "prompt", "session": sid, "text": text})
        item["clean"] = False

def session_event(state, event):
    """Apply one tab input or server update and return ordered outbound effects."""
    ui = state["ui_text"]
    words = {"unnamed": ui["session_unnamed"], "opening": ui["session_new_prompt"]}
    s = {"menu": {"open": False, "lit": None}, "modal": None, "archived": [],
         "output": _empty_output(), "page": "session", "problem": "", "draft": ""}
    s.update(state)
    s["tab_title"] = s["ai_title"]
    s["sessions"] = [dict(item, label = session_label(item, words)) for item in state["sessions"]]
    s["output"] = dict(s["output"])
    s["outputs"] = dict(state.get("outputs", {}))
    if s["page"] == "session":
        s["outputs"][str(s["shown"])] = s["output"]
    effects = []
    if "key" in event:
        _key(s, event["key"], words, effects)
    elif "scroll" in event:
        s["output"]["scroll"] = event["scroll"]
    elif "find" in event:
        s["output"].update({"find_open": True, "find_query": event["find"]})
    elif event.get("server") == "made" and s["awaiting"] and event["id"] > s["awaiting"]:
        sid = event["id"]
        s["sessions"] = [{"id": sid, "ai": s["ai"], "clean": True}] + s["sessions"]
        s["awaiting"] = 0
        _select(s, sid)
        if words["opening"]:
            effects.append({"send": "prompt", "session": sid, "text": words["opening"], "opening": True, "hidden": True})
    elif event.get("server") == "entry":
        for item in s["sessions"]:
            if item["id"] == event["session"]:
                item["entries"] = item.get("entries", []) + [event]
                if event["kind"] not in ["notice", "ai", "tool"]:
                    item["clean"] = False
    elif "type" in event:
        s["draft"] = event["type"]
        if event.get("send", True):
            for item in s["sessions"]:
                if item["id"] == s["shown"]:
                    _typed(item, s["draft"], effects)
                    s["draft"] = ""
    s["visible_person_entries"] = []
    for item in s["sessions"]:
        item["label"] = session_label(item, words)
        if item["id"] == s["shown"] and s["page"] == "session":
            s["visible_person_entries"] = [e["text"] for e in item.get("entries", []) if e["kind"] == "person"]
    return {"state": s, "effects": effects}
