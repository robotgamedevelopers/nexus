load("client/accounts.star", account_window = "describe")
"""The window application. The platform draws the panels and captures the declared keys."""

# Curves are [fraction of cycle, level] pairs. The native renderer moves between them as the curve's *_motion says.
def _clock(state, config):
    clock = state.get("ui", {}).get("clock")
    settings = config.get("clock", {})
    if not clock or not settings.get("visible", True):
        return ""
    weekdays = settings.get("weekdays", ["Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"])
    months = settings.get("months", ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"])
    hour = clock["hour"]
    values = {
        "weekday": weekdays[clock["weekday"]], "day": str(clock["day"]),
        "month": months[clock["month"] - 1], "year": str(clock["year"]),
        "hour12": str(hour % 12 or 12), "hour24": ("0" if hour < 10 else "") + str(hour),
        "minute": ("0" if clock["minute"] < 10 else "") + str(clock["minute"]),
        "second": ("0" if clock["second"] < 10 else "") + str(clock["second"]),
        "ampm": settings.get("am", "AM") if hour < 12 else settings.get("pm", "PM"),
    }
    text = settings.get("format", "{weekday} {day} {month} {hour12}:{minute} {ampm}")
    for key, value in values.items():
        text = text.replace("{" + key + "}", value)
    return text

def _prompt_style(config):
    style = dict(config.get("prompt_style", {}))
    if "caret_curve" not in style:
        seconds = style.get("caret_seconds", 1.5)
        top = min(style.get("caret_hold", 0.1) / seconds, 0.45)
        bottom = min(style.get("caret_bottom_hold", style.get("caret_hold", 0.1)) / seconds, 0.45)
        rise = (1.0 - top - bottom) / (1.0 + style.get("caret_fall_ratio", 0.5))
        points = [[0, 0], [rise, 1]]
        if top > 0:
            points.append([rise + top, 1])
        if bottom > 0:
            points.append([1.0 - bottom, 0])
        style["caret_curve"] = points + [[1, 0]]
    # How the caret moves between the curve's keyframes: "ease" (slows to a stop at each) or "linear" (constant speed).
    if "caret_motion" not in style:
        style["caret_motion"] = "ease"
    return style

def _transcript_style(config):
    style = dict(config.get("transcript_style", {}))
    if "scanner_curve" not in style:
        style["scanner_curve"] = [[0, 0], [0.5, 1], [1, 0]]
    # How the scanner's head moves between the curve's keyframes: "ease" (slows into each end) or "linear" (constant
    # speed, an instant bounce). Glenn, 2026-11-30, of linear: "the constant time looks terrible. Please go back to ease-in".
    if "scanner_motion" not in style:
        style["scanner_motion"] = "ease"
    return style

# Forks can extend this ordered command reference in their client config.
_COMMAND_HELP = {
    "/help": "Show all commands and keyboard actions.",
    "/model": "Open the model selector. Use /model <model> [effort] to switch directly.",
    "/effort": "Open the effort selector. Use /effort <level> to switch directly.",
    "/secrets": "View this account’s vault. Use /secrets set NAME to store a value.",
    "/usage": "Show subscription usage for this conversation’s selected account.",
    "/info": "Show the AI, account, model, effort, repository and working directories.",
    "/clear": "Stop the current turn, discard queued prompts and clear the conversation and its context. When signed out, clear the local conversation.",
    "/goal": "Show the active goal for this session.",
    "/goal <text>": "Send the text now, then repeat every five minutes across any harness. Replaces the previous goal.",
    "/goal clear": "Stop future goal repetitions and remove its orange bubble (same as /goal off).",
    "/goal off": "Stop future goal repetitions and remove its orange bubble. Command–Delete does this too.",
    "/compact": "Compact the current conversation context.",
    "/account": "Choose this AI's account: its signed-in accounts, and signing in to another.",
    "/select [email]": "Select an account for this conversation. Omit the email to choose from this AI’s slots.",
    "/switch [email]": "The same as /select: switch this conversation to that account, or choose from the list.",
    "/login": "Choose a configured account slot to sign in. Other saved logins stay available.",
    "/logout": "Sign out of this AI's account and delete its saved login, after a confirm that names the email.",
    "/quiet": "Mute sounds for this conversation and selected account.",
    "/quiet off": "Restore sounds for this conversation and selected account.",
    "/loud": "Turn sounds back on (same as /quiet off).",
    "/restart": "Quit and relaunch this Nexus window, keeping its tabs, drafts and overlay. Restarts the client only: never the server or any AI's session.",
    "/stop": "Stop the current AI turn (same as Command–Escape).",
    "/close": "Close this session, after a confirm. Its place under the session limit is freed; the server keeps its transcript, never reuses its id, and starts a new session for this AI.",
    "/quit": "Quit this nexus window only. The server, its AIs and sessions keep running.",
}

# Every Nexus slash command: where it is answered, and whether it needs the model (docs/policy.md, "The command table").
# Glenn, 2026-11-30: "while i was stuck in out of credits, /info didn't work" and "you should think about all the slash
# commands and which ones MUST wowrk even when out of credits."; of the ones that need the model, "I'd prefer if you just
# queue these up or discard them. I don't need chatty responses."
#
# A command Nexus itself answers, or one that changes the conversation's own settings, runs in every state (out of
# credits, signed out, mid-turn) and is never sent to the AI as a prompt: prompt_command below is these names, which
# keeps the account reminder's Enter and the window's sign-in off them. Only a command that needs the model to do work
# may wait, with no notice: it goes as a prompt does. None of Nexus's own does. A line starting with "/" that is not here
# goes to the AI as any prompt does, with no notice.
#
# Each row: (where it is answered, whether it needs the model). "window" is this policy (prompt_key and the key bindings below) and src/view.cpp promptKey; "server" is
# server/conversation.star's _command, applied by Hub::applyMessage, which marks each answer so hide mode shows it. The
# window sends a server command up as the person's text, and the server answers it and never hands it to a driver
# (sync_unit every_command_answered_out_of_credits_and_signed_out answers each server row; the list there and
# conversation.star's _command change with this table).
_COMMANDS = {
    # Where the person stands.
    "/help": ("window", False),
    "/info": ("server", False),
    "/usage": ("server", False),
    # The way out: another account, a sign-in, a sign-out.
    "/account": ("window", False),
    "/select": ("window", False),
    "/switch": ("window", False),
    "/login": ("window", False),
    "/logout": ("window", False),
    # The conversation's own settings. /model and /effort alone open the window's picker, whose choice the server sets.
    # /goal <text> stores the goal (a setting), and its text then goes as the person's own prompt, as any prompt does.
    # /compact only marks the next turn to start from Nexus's own transcript handoff (compact_context): it asks the
    # model for nothing. /clear signed out clears the window's own copy (clear_local).
    "/model": ("server", False),
    "/effort": ("server", False),
    "/goal": ("server", False),
    "/compact": ("server", False),
    "/clear": ("server", False),
    "/quiet": ("window", False),
    "/loud": ("window", False),
    "/secrets": ("window", False),
    # Control of the session and the window.
    "/stop": ("window", False),
    "/close": ("window", False),
    "/restart": ("window", False),
    "/quit": ("window", False),
}

# The commands that run in every state and never go to the AI as a prompt: every one that needs no model.
_NEXUS_COMMANDS = [name for name, (answered, needs_model) in _COMMANDS.items() if not needs_model]

# The keys that open the model and effort pickers on an AI's prompt; a repeat of a picker's own key steps to its next
# choice. A fork changes or empties them with model_effort_keys in its config.
_MODEL_EFFORT_KEYS = {"Command+M": "model", "Command+E": "effort"}

# The keys that toggle hide mode, on every tab (docs/policy.md, "Hide mode"). Command-H (Glenn, 2026-11-30: "For
# example, if I go cmd-h"); macOS's own Hide in the application menu loses the key (src/key_forward.h). A fork changes
# or empties them with hide_mode_keys in its config.
_HIDE_MODE_KEYS = ["Command+H"]

# The keys that reload a dashboard tab's page, as a browser's reload does: its page and code fetched again from the
# server (Glenn, 2026-11-30: "add this functionality for any dashboard with cmd-r"). Bound on dashboard tabs only, so an
# AI's or a terminal's tab never sees them. A fork changes or empties them with reload_dashboard_keys in its config.
_RELOAD_DASHBOARD_KEYS = ["Command+R"]

# What /close says before it closes anything, and the draft it leaves to confirm with. A fork rewords them with
# close_session in its config.
_CLOSE_SESSION = {
    "confirm": "/close confirm",
    "ask": "Press Enter to close this session. Its place under the session limit is freed, the server keeps its transcript and never reuses its id, and a new session with this AI starts. Clear the prompt to keep it open.",
}

def _close_words(config):
    words = dict(_CLOSE_SESSION)
    words.update(config.get("close_session", {}))
    return words

def _cell(text):
    # A table cell holds one line: a literal bar would split it, and a line feed would end the table.
    return text.replace("|", "\\|").replace("\n", " ")

def _key(text):
    # Each chord in code. " / " separates alternatives and "   " a key from its description in older rows.
    return " / ".join(["`" + part.strip() + "`" for part in text.split(" / ") if part.strip()])

def _section(title, header, rows):
    # A heading, then a two-column table: one row per key or command, the description short and plain. The first
    # line opens with a blank line so that the notices, joined by line feeds, read as separate Markdown blocks.
    lines = [{"op": "notice", "text": "\n### " + title},
             {"op": "notice", "text": "| " + header[0] + " | " + header[1] + " |"},
             {"op": "notice", "text": "|:--|:--|"}]
    for key, description in rows:
        lines.append({"op": "notice", "text": "| " + _cell(key) + " | " + _cell(description) + " |"})
    return lines

def _help(config):
    ui_keys = config.get("ui_keys", {})
    submit = ui_keys.get("submit", "Enter") or "(disabled)"
    queue = ui_keys.get("queue", "Command+Enter") or "(disabled)"
    commands = dict(_COMMAND_HELP)
    commands.update(config.get("command_help", {}))
    hotkey = config.get("overlay_hotkey", {})
    overlay = hotkey.get("modifiers", "Command") + "+" + hotkey.get("code", "Backquote")
    window = [
        (_key(overlay), "Show or hide the overlay (the ~ key by default); brings it forward when another app has focus."),
        ("`⌘Q` (macOS overlay)", "Hide Nexus and keep its connection running."),
        ("`Escape`", "Close the current picker or dialog first; otherwise hide the overlay. Terminals receive Escape."),
        (_key("Command+= / Command+Shift++ / Command+-"), "Increase / decrease text size (⌘+ / ⌘−)."),
        ("Focus protection", "While open, Nexus rejects unsolicited desktop focus changes where supported; explicit app switching and browser sign-in handoffs yield."),
    ]
    tabs = [
        ("`Command+1` … `Command+9`, `Command+0`", "Select tabs 1–10."),
        (_key("Command+T / Command+W"), "Open a terminal / close a closable tab."),
        ("Terminal tabs", "Ordinary typing and terminal control keys go to the terminal; Nexus shortcuts remain available."),
    ]
    reload_keys = config.get("reload_dashboard_keys", _RELOAD_DASHBOARD_KEYS)
    if reload_keys:
        tabs.append((" / ".join(["`" + k + "`" for k in reload_keys]), "On a dashboard tab: reload its page, fetching the page and its code from the server again, as a browser's reload. The page on screen stays until the new one has drawn."))
    prompt = []
    if config.get("hold_on_enter", False):
        prompt += [(_key(submit), "Hold the current message. The same key on an empty prompt sends held messages."),
                   (_key(queue), "Send held messages and the current draft immediately.")]
    else:
        prompt += [(_key(submit), "Send the current prompt."), (_key(queue), "Queue the current prompt.")]
    prompt += [
        (_key(submit + " / " + queue), "Return to the newest messages when holding or sending from history."),
        ("`Shift+Enter`", "Insert a newline in the prompt."),
        ("`Command+Escape`", "Stop the current AI turn. Use `/goal off` to stop future goal reminders."),
        ("`Tab`", "Complete `/model` and `/effort` choices in the prompt."),
        (_key("ArrowUp / ArrowDown") + ", `Enter`", "Move through model and effort choices, then confirm. Escape cancels."),
        ("Double-click", "Quote the double-clicked paragraph of the transcript at the end of the prompt, with the cursor on the line below it, ready to reply. Nothing is sent."),
    ]
    hide_keys = config.get("hide_mode_keys", _HIDE_MODE_KEYS)
    if hide_keys:
        prompt.append((" / ".join(["`" + k + "`" for k in hide_keys]), "Hide mode, on by default: every AI's transcript shows only the AI's own writing and yours, and hides commands, tool output, notices and messages from other AIs. Press again to show everything; the choice is kept."))
    editing = [
        ("`⌘/Control+A` / `C` / `X` / `V`", "Select all / copy / cut / paste in the prompt. Nexus also accepts its Command+V paste shortcut."),
        (_key("ArrowUp / ArrowDown"), "Move the prompt cursor by a displayed line, wrapped lines included. Shift extends the selection."),
        (_key("Backspace / Delete"), "Delete text at the editing cursor."),
        (_key("Option/Control+Left / Right"), "Move by words where no Nexus tab shortcut claims the key; Shift selects."),
        (_key("Option/Control+Backspace / Delete"), "Delete the previous / next word."),
        (_key("⌘/Control+Home / End"), "Move to the start / end of the prompt; Shift selects."),
    ]
    references = [
        ("tab_navigation", {"Command+ArrowLeft": -1, "Command+ArrowRight": 1}, "Select previous / next tab.", tabs),
        ("tab_reorder", {"Command+Shift+PageUp": -1, "Command+Shift+PageDown": 1}, "Move the current tab left / right.", tabs),
        ("prompt_selection_shortcuts", {"Command+Shift+ArrowLeft": "start", "Command+Shift+ArrowRight": "end"}, "Select from the prompt cursor to the start / end of the whole prompt.", editing),
        ("clear_draft_keys", ["Command+Backspace", "Command+Delete"], "Clear the draft and held message, and stop the active goal.", editing),
        ("transcript_scroll_keys", {"Command+ArrowUp": "top", "Command+ArrowDown": "bottom", "Control+ArrowUp": "top", "Control+ArrowDown": "bottom", "PageUp": "page_up", "PageDown": "page_down"}, "Scroll the transcript.", prompt),
        ("account_picker_shortcuts", {}, "Open the account picker.", prompt),
        ("account_picker_keys", {"ArrowUp": "previous", "ArrowDown": "next", "Enter": "confirm", "Escape": "cancel"}, "Navigate / confirm / close the open account picker.", prompt),
        ("limit_choice_keys", {"account": "Command+Shift+A", "model": "Command+Shift+O"}, "Choose another account / model when a usage-limit choice is shown.", prompt),
        ("copy_message_keys", _COPY_MESSAGE_KEYS, "Copy the selected message, or the newest reply, as Markdown.", prompt),
        ("find_keys", _FIND_KEYS, "Find in this conversation: open the find bar, next / previous match.", prompt),
        ("find_bar_keys", _FIND_BAR_KEYS, "In the find bar: next / previous match, close.", prompt),
    ]
    for name, defaults, description, rows in references:
        value = config.get(name, defaults)
        keys = list(value.values()) if name == "limit_choice_keys" else list(value)
        if keys:
            rows.append((" / ".join(["`" + k + "`" for k in keys]), description))
    for chord, kind in config.get("model_effort_keys", _MODEL_EFFORT_KEYS).items():
        prompt.append((_key(chord), "Open the " + kind + " picker for the selected AI; press it again to step to the next " + kind + ". The draft is kept."))
    for chord, command in config.get("account_shortcuts", {}).items():
        prompt.append(("`" + chord + "`", "Account command: " + command + "."))
    for plugin in config.get("tab_types", []):
        for key, description in [("open", "Open"), ("close", "Close"), ("invoke", "Invoke service for")]:
            if plugin.get(key):
                tabs.append(("`" + plugin[key] + "`", description + " " + plugin.get("title", plugin["id"]) + "."))
    rows = [("`" + cmd + "`", description) for cmd, description in commands.items()]
    out = [{"op": "draft", "text": ""},
           {"op": "notice", "text": "## Nexus help\n\nKeys and commands for this window. Command means ⌘ on macOS and iPad, Alt on Windows and Linux. Slash commands run directly, without holding."}]
    out += _section("Slash commands", ["Command", "What it does"], rows)
    out += _section("Window and overlay", ["Key", "Action"], window)
    out += _section("Tabs", ["Key", "Action"], tabs)
    out += _section("Prompt and transcript", ["Key", "Action"], prompt)
    out += _section("Editing the prompt", ["Key", "Action"], editing)
    return out

# Keys of a focused AI-output selection. Enter quotes it into the prompt. (A double-click quotes a paragraph straight
# into the prompt and makes no selection: AGENTS.md, AI tabs.)
_OUTPUT_SELECTION_KEYS = {"Shift+ArrowUp": "previous", "Shift+ArrowDown": "next", "Escape": "dismiss", "Enter": "quote"}
# Copy the message holding the output selection, or the newest reply, as its Markdown source.
_COPY_MESSAGE_KEYS = ["Command+Shift+C"]
# The find bar: open it (or focus it), and step through its matches while it is open.
_FIND_KEYS = {"Command+F": "open", "Command+G": "next", "Command+Shift+G": "previous"}
_FIND_BAR_KEYS = {"Enter": "next", "Shift+Enter": "previous", "Escape": "close"}

def _shortcuts():
    keys = [["Command+" + digit, "select_tab", pos] for pos, digit in enumerate("1234567890".elems())]
    keys.extend([
        ["Command+=", "zoom", 1],
        ["Command+Shift++", "zoom", 1],
        ["Command+-", "zoom", -1],
        ["Command+T", "open_terminal"],
        ["Command+W", "close_tab"],
        ["Command+Escape", "stop"],
    ])
    return keys

def _bind(shortcuts, chord, command):
    return [k for k in shortcuts if k[0] != chord] + [[chord] + command]

# A fork orders groups, assigns tab types and grants each group's operations.
_BUILTINS = [
    {"id": "dashboards", "types": ["dashboard"], "closable": False},
    {"id": "ais", "types": ["ai"], "closable": False},
    {"id": "terminals", "types": ["terminal"], "closable": True},
]

def _tab_groups(config, plugins):
    groups = []
    by_id = {}
    assigned = {}
    for row in config.get("tab_groups", _BUILTINS):
        group = {"id": row["id"], "types": list(row.get("types", [])),
                 "closable": row.get("closable", False), "accepts_from": row.get("accepts_from", [])}
        if group["id"] in by_id:
            fail("repeated tab group " + group["id"])
        groups.append(group)
        by_id[group["id"]] = group
        for t in group["types"]:
            assigned[t] = True
    declared = dict(by_id)
    # Keep existing profiles: a registered plugin names its group directly,
    # and an explicit per-type close key enables closing in its implicit group.
    for row in _BUILTINS + [{"id": p["group"], "types": [p["id"]], "closable": bool(p.get("close"))} for p in plugins]:
        t = row["types"][0]
        if t in assigned:
            continue
        if row["id"] not in by_id:
            by_id[row["id"]] = {"id": row["id"], "types": [], "closable": row["closable"], "accepts_from": []}
            groups.append(by_id[row["id"]])
        elif row["id"] not in declared and row["closable"]:
            by_id[row["id"]]["closable"] = True
        by_id[row["id"]]["types"].append(t)
        assigned[t] = True
    return groups

def _panels(state):
    if state["tab"] == "terminal":
        return ["terminal"]
    if state["tab"] == "dashboard":
        return ["board"]
    if state["tab"] == "ai" and state["prompt_open"] and state.get("needs_sign_in", False):
        return ["account", "prompt"]
    panels = ["transcript"]
    if state["tab"] == "ai":
        if state["prompt_open"]:
            panels.extend(["account", "prompt"])
        elif state["has_status"]:
            panels.append("status")
    elif state["has_status"] and state.get("tab_count", 0) == 0:
        # No tab yet: the link's state (connecting, or why it failed) is all the window has to show.
        panels.append("status")
    return panels

def handle(event, state, config):
    if event == "quote_width":
        return config.get("quote_style", {}).get("outline_width", 3)
    if event == "quote_marks":
        return config.get("quote_style", {}).get("show_marks", False)
    if event == "overlay":
        return config.get("overlay_hotkey", {"modifiers": "Command", "code": "Backquote"})
    if event == "lock":
        return {"idle_minutes": config.get("lock_idle_minutes", 10)}
    if event == "window":
        shortcuts = _shortcuts()
        for chord in config.get("hide_mode_keys", _HIDE_MODE_KEYS):
            shortcuts = _bind(shortcuts, chord, ["hide_mode"])
        count = state.get("tab_count", 0)
        if count:
            for chord, direction in config.get("tab_navigation", {"Command+ArrowLeft": -1, "Command+ArrowRight": 1}).items():
                target = state["active_tab"] + direction
                target = target % count if config.get("tab_navigation_wrap", False) else max(0, min(target, count - 1))
                shortcuts = _bind(shortcuts, chord, ["select_tab", target])
            for chord, direction in config.get("tab_reorder", {"Command+Shift+PageUp": -1, "Command+Shift+PageDown": 1}).items():
                shortcuts = _bind(shortcuts, chord, ["move_tab", direction])
        if state["tab"] == "dashboard":
            for chord in config.get("reload_dashboard_keys", _RELOAD_DASHBOARD_KEYS):
                shortcuts = _bind(shortcuts, chord, ["reload_dashboard"])
        if state["tab"] == "ai":
            for chord, edge in config.get("prompt_selection_shortcuts", {"Command+Shift+ArrowLeft": "start", "Command+Shift+ArrowRight": "end"}).items():
                shortcuts = _bind(shortcuts, chord, ["select_prompt", edge])
            if state["prompt_open"] and not state.get("account_picker_open"):
                for chord, kind in config.get("model_effort_keys", _MODEL_EFFORT_KEYS).items():
                    if kind in ["model", "effort"]:
                        shortcuts = _bind(shortcuts, chord, ["account_action", "picker:" + kind])
            for chord, command in config.get("account_shortcuts", {}).items():
                shortcuts = _bind(shortcuts, chord, ["account_command", command])
            for chord, command in config.get("account_picker_shortcuts", {}).items():
                if config.get("centered_account_menu", False) and not state.get("account_picker_open") and not state.get("needs_sign_in") and command in ["previous", "next"]:
                    command = "open"
                shortcuts = _bind(shortcuts, chord, ["account_picker", command])
        types = config.get("tab_types", [])
        groups = _tab_groups(config, types)
        tab_type = state.get("type", "") if state["tab"] == "extension" else state["tab"]
        group_id = state.get("group", "")
        group = None
        # Before its first layout a tab takes its type’s group. A permitted drag can change it.
        assigned_group = None
        for candidate in groups:
            if candidate["id"] == group_id:
                group = candidate
            if tab_type in candidate["types"]:
                assigned_group = candidate
        if group == None:
            group = assigned_group
        closable = group["closable"] if group != None else False
        panels = _panels(state)
        caption = ""
        for plugin in types:
            if plugin.get("open"):
                shortcuts = _bind(shortcuts, plugin["open"], ["open_tab", plugin["id"]])
            if state["tab"] == "extension" and state["type"] == plugin["id"]:
                panels = list(plugin.get("panels", ["native"] if plugin.get("native") else ["label"]))
                caption = plugin.get("label", plugin["title"])
                if type(plugin.get("closable", True)) != "bool":
                    fail("tab type closable must be a boolean")
                if not plugin.get("closable", True):
                    closable = False
                if plugin.get("close"):
                    shortcuts = _bind(shortcuts, plugin["close"], ["close_tab"])
                if plugin.get("invoke"):
                    shortcuts = _bind(shortcuts, plugin["invoke"], ["invoke_service"])
        if state["tab"] == "extension" and panels == ["transcript"]:
            panels = ["label"]
            caption = "This tab type is no longer registered."
            if group == None:
                closable = True
        account_button = ""
        model_button = ""
        offer = state.get("limit_offer")
        if state["tab"] == "ai" and offer:
            panels = ["transcript", "limit_choice"]
            account = offer["account"]
            model = offer["model"]
            model_name = "Opus" if model == "opus" else model
            if not offer["connected"]:
                caption = "Reconnecting to resume the Fable choice…"
            elif offer["waiting"]:
                caption = "Waiting for the server to resume the conversation…"
            else:
                if account and model:
                    caption = "Out of Fable. Switch to another account or drop to " + model_name + "?"
                elif account:
                    caption = "Out of Fable. Switch to another account?"
                elif model:
                    caption = "Out of Fable. Drop to " + model_name + "?"
                else:
                    caption = "Out of Fable. No other account or model is available."
                keys = config.get("limit_choice_keys", {})
                if account:
                    chord = keys.get("account", "Command+Shift+A")
                    account_button = "Switch to " + account + "  (" + chord + ")"
                    if not state.get("account_picker_open"):
                        shortcuts = _bind(shortcuts, chord, ["resolve_limit", "account"])
                if model:
                    chord = keys.get("model", "Command+Shift+O")
                    model_button = "Use " + model_name + "  (" + chord + ")"
                    if not state.get("account_picker_open"):
                        shortcuts = _bind(shortcuts, chord, ["resolve_limit", "model"])
        if config.get("centered_account_menu", False) and state.get("needs_sign_in") and "account" in panels:
            shortcuts = _bind(shortcuts, "Escape", ["account_picker", "cancel"])
        if state.get("account_picker_open", False):
            if config.get("centered_account_menu", False):
                panels = ["transcript", "account", "prompt"]
            for chord, command in config.get("account_picker_keys", {"ArrowUp": "previous", "ArrowDown": "next", "Enter": "confirm", "Escape": "cancel"}).items():
                shortcuts = _bind(shortcuts, chord, ["account_picker", command])
        account = state.get("sign_in_account") or {}
        provider = account.get("provider", "")
        directory = config.get("nova_ais", {})
        ai = directory.get("ais", {}).get(account.get("ai", ""), {})
        provider = provider or ai.get("harness", "")
        display = directory.get("providers", {}).get(provider, provider)
        window = {
            "sign_in_heading": "Please sign in to " + display if display else "Please sign in",
            "sounds": config.get("sounds", {}),
            "ui_style": config.get("ui_style", {}),
            "ui_colors": config.get("ui_colors", {}),
            "ui_palette": config.get("ui_palette", {}),
            "ui_text": config.get("ui_text", {}),
            "ui_keys": config.get("ui_keys", {}),
            "ui_flags": config.get("ui_flags", {}),
            "ui_fonts": config.get("ui_fonts", {}),
            "ui_scroll": config.get("ui_scroll", {}),
            "clock_text": _clock(state, config),

            "message_card": config.get("message_card", {"fill":"#303030", "ink":"#ffffff", "email_ink":"#477fba", "text_size":34, "radius":20}),
            "transcript_style": _transcript_style(config),
            "centered_account_menu": config.get("centered_account_menu", False),
            "sign_in_on_select": config.get("sign_in_on_select", False),
            "account_auto_label": config.get("account_auto_label", "auto"),
            "show_tabs": config.get("show_tabs", True),
            "reorder_tabs": config.get("reorder_tabs", True),
            "prompt_command": False,
            "prompt_style": _prompt_style(config),
            "tab_style": config.get("tab_style", {}),
            "notification_quiet_ais": config.get("notification_quiet_ais", []),
            "account_menu": config.get("account_menu", {}),
            "overlay_opacity": config.get("overlay_opacity", 0.60),
            "tab_groups": groups,
            "closable": closable,
            "shortcuts": shortcuts,
            "panels": panels,
            "tab_types": types,
            "label": caption,
            "limit_account_label": account_button,
            "limit_model_label": model_button,
        }
        words = state.get("ui", {}).get("draft", "").split()
        # A Nexus command (_COMMANDS) runs in every state, out of credits and signed out too: the account reminder's
        # Enter (client/accounts.star) and the window's sign-in leave it to the prompt, and it never goes to the AI.
        window["prompt_command"] = bool(words) and (words[0] == "/help" or words[0] in config.get("prompt_commands", _NEXUS_COMMANDS))
        tabs = state.get("ui", {}).get("tabs", [])
        if config.get("centered_account_menu", False) or config.get("tab_labels"):
            window["tab_titles"] = [(t["label"][:1].upper() + t["label"][1:]) if t["kind"] == "ai" else config.get("tab_labels", {}).get(t["kind"], t["label"]) for t in tabs]
        if config.get("centered_account_menu", False):
            window = account_window(window, state, config)
        if state["tab"] == "ai" and state["prompt_open"]:
            ui = state.get("ui", {})
            draft = ui.get("draft", "")
            catalog = ui.get("catalog", {})
            models = catalog.get("models", {})
            order = [m for m in catalog.get("order", models.keys()) if m in models and m != "default"]
            model = ui.get("model")
            if not model or model == "default":
                model = order[0] if order else ""
            efforts = models.get(model, [])
            kind = ui.get("choice_kind", "")
            lists = {"model": order, "effort": efforts}
            if not kind and len(words) == 1 and words[0] in ["/model", "/effort"] and not window.get("account_items") and not state.get("account_picker_open"):
                window["shortcuts"] = _bind(window["shortcuts"], "Enter", ["account_action", "picker:" + words[0][1:]])
            if kind in lists:
                values = lists[kind]
                current_effort = ui.get("effort") or catalog.get("default_efforts", {}).get(model)
                selected = ui.get("choice_value") or (model if kind == "model" else current_effort)
                index = values.index(selected) if selected in values else 0
                targets = catalog.get("resolved", {}) if kind == "model" else {}
                items = [{"text": "Model" if kind == "model" else "Effort"}]
                if not values:
                    items.append({"text": "No choices reported yet"})
                for i, value in enumerate(values):
                    target = targets.get(value)
                    items.append({"text": value + (" → " + target if target and target != value else ""),
                                  "action": "choose:" + value, "selected": i == index})
                window["account_items"] = items
                window["panels"] = ["transcript", "account", "prompt"]
                window["shortcuts"] = [b for b in window["shortcuts"] if b[1] == "select_tab"]
                keys = {"Escape": "picker:close"}
                # The picker's own key steps to its next choice, wrapping; the other picker's key changes to it.
                for chord, other in config.get("model_effort_keys", _MODEL_EFFORT_KEYS).items():
                    if other == kind and values:
                        keys[chord] = "point:" + values[(index+1) % len(values)]
                    elif other in ["model", "effort"]:
                        keys[chord] = "picker:" + other
                if values:
                    keys.update({"ArrowUp": "point:" + values[(index-1) % len(values)],
                                 "ArrowDown": "point:" + values[(index+1) % len(values)], "Enter": "choose:" + values[index]})
                for chord, operation in keys.items():
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["account_action", operation])
            completions = [("/model ", order), ("/effort ", efforts)]
            if len(words) >= 2 and words[0] == "/model" and words[1] in models:
                completions.append(("/model " + words[1] + " ", models[words[1]]))
            for command, choices in completions:
                if draft.startswith(command) and choices:
                    value = draft[len(command):]
                    matches = [v for v in choices if v.startswith(value)]
                    if value in choices:
                        next_value = choices[(choices.index(value) + 1) % len(choices)]
                    elif matches:
                        next_value = matches[0]
                    else:
                        continue
                    window["shortcuts"] = _bind(window["shortcuts"], "Tab", ["replace_draft", command + next_value])
        if state["tab"] == "ai" and state["prompt_open"]:
            for chord, direction in config.get("transcript_scroll_keys", {
                    "Command+ArrowUp": "top", "Command+ArrowDown": "bottom",
                    "Control+ArrowUp": "top", "Control+ArrowDown": "bottom",
                    "PageUp": "page_up", "PageDown": "page_down"}).items():
                if not any([b[0] == chord and b[1] in ["account_picker", "account_action", "account_command"] for b in window["shortcuts"]]):
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["scroll_transcript", direction])
        # The account commands typed in the prompt run as Nexus's own, never as a prompt to the AI (Glenn, 2026-12-01:
        # "/switch glenn.fiedler@gmail.com" went to the AI). Only an open picker owns Enter over them; the sign-in
        # reminder's card does not (_COMMANDS: a Nexus command runs signed out too), so they bind with the card up.
        if state["tab"] == "ai" and state["prompt_open"] and not state.get("account_picker_open") and not state.get("ui", {}).get("choice_kind"):
            command = state.get("ui", {}).get("draft", "").strip()
            # /switch is /select by another name (Glenn, 2026-11-30: "switching did not work"): both, everywhere.
            if command.split()[:1] in [["/select"], ["/switch"]]:
                for chord in ["Enter", "Command+Enter"]:
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["account_menu", "select"])
            elif command in ["/account", "/login"]:
                for chord in ["Enter", "Command+Enter"]:
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["account_menu", command[1:]])
        if state["tab"] == "ai" and state["prompt_open"] and not state.get("account_picker_open") and not window.get("account_items") and not state.get("ui", {}).get("choice_kind"):
            ui = state.get("ui", {})
            saved = ui.get("signed_in_accounts", [])
            current = ui.get("current", "")
            if saved and (not ui.get("draft") or ui.get("output_focused")):
                for chord, step in config.get("account_switch_keys", {"ArrowUp": -1, "ArrowDown": 1}).items():
                    if step in [-1, 1]:
                        index = (saved.index(current) + step) % len(saved) if current in saved else (0 if step > 0 else -1)
                        if saved[index] != current:
                            window["shortcuts"] = _bind(window["shortcuts"], chord, ["account_action", "switch:" + saved[index]])
            # A focused AI selection owns its keys over the draft's: Enter quotes it into the prompt even while the
            # draft holds /select, and its Shift+Up/Down are not the plain Up/Down of account switching.
            if ui.get("ai_selection"):
                for chord, op in config.get("output_selection_keys", _OUTPUT_SELECTION_KEYS).items():
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["output_selection", op])
            for chord in config.get("clear_draft_keys", ["Command+Backspace", "Command+Delete"]):
                window["shortcuts"] = _bind(window["shortcuts"], chord, ["clear_composer"])
            for chord in config.get("copy_message_keys", _COPY_MESSAGE_KEYS):
                window["shortcuts"] = _bind(window["shortcuts"], chord, ["copy_message"])
            # The find bar over this tab's transcript. While it is open its keys come last, so they win: Enter and
            # Shift+Enter step through the matches instead of holding or sending, Escape closes the bar before it
            # hides the overlay, and plain Up/Down stay out of account switching.
            for chord, op in config.get("find_keys", _FIND_KEYS).items():
                if op == "open" or ui.get("find_open"):
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["find", op])
            if ui.get("find_open"):
                window["shortcuts"] = [b for b in window["shortcuts"] if b[1] != "account_action" or not b[2].startswith("switch:")]
                for chord, op in config.get("find_bar_keys", _FIND_BAR_KEYS).items():
                    window["shortcuts"] = _bind(window["shortcuts"], chord, ["find", op])
                if "transcript" in window["panels"]:
                    at = window["panels"].index("transcript")
                    window["panels"] = window["panels"][:at] + ["find"] + window["panels"][at:]
        if state["tab"] == "ai" and state.get("needs_sign_in"):
            if state.get("ui", {}).get("help_visible") and state.get("ui", {}).get("dismissed") and not state.get("account_picker_open"):
                window["panels"] = ["transcript", "prompt"]
                window["account_items"] = []
        if state["tab"] == "ai" and state.get("ui", {}).get("goal_active"):
            for chord in config.get("clear_draft_keys", ["Command+Backspace", "Command+Delete"]):
                window["shortcuts"] = _bind(window["shortcuts"], chord, ["clear_composer"])
        return window
    if event == "prompt_key":
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/help":
            return _help(config)
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/restart":
            return [{"op": "restart"}]
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].split()[:1] == ["/restart"]:
            return [{"op": "notice", "text": "/restart takes nothing after it. It restarts this window only, never the server or any AI's session."}]
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() in ["/quiet", "/quiet off", "/loud"]:
            return [{"op": "quiet" if state["text"].strip() == "/quiet" else "loud"}]
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/stop":
            return [{"op": "stop"}]
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/quit":
            return [{"op": "quit"}]
        close = _close_words(config)
        if state["key"] == "Enter" and state["text"].strip() == close["confirm"]:
            return [{"op": "close_session"}]
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].strip() == "/close":
            return [{"op": "draft", "text": close["confirm"]}, {"op": "notice", "text": close["ask"]}]
        if state["key"] in ["Enter", "Command+Enter"] and state["text"].split()[:1] == ["/close"]:
            return [{"op": "notice", "text": "Type /close and press Enter: it asks before it closes this session."}]
        if state["key"] == "Enter" and state.get("signed_out") and state["text"].strip() == "/clear":
            return [{"op": "clear_local"}]
        if state["text"] == "/logout":
            if state["key"] == "Enter":
                return [{"op": "sign_out"}]
            return [{"op": "notice", "text": "Press Enter to sign out of the selected account."}]
        # A command the window answers (_COMMANDS) that nothing above or its key took (words after one that takes none,
        # say) is the window's, never a prompt: it is not sent, the draft stays, and the line says how to use it (Glenn,
        # 2026-12-01: "/switch glenn.fiedler@gmail.com" went to the AI).
        words = state["text"].split()
        if (state["key"] in ["Enter", "Command+Enter"] and words and
                _COMMANDS.get(words[0], ("", False))[0] == "window"):
            usage = [k + ": " + v for k, v in _COMMAND_HELP.items() if k.split()[0] == words[0]]
            return [{"op": "notice", "text": words[0] + " is a Nexus command, so it was not sent to the AI." +
                     (" " + usage[0] if usage else "")}]
        # An empty Enter while the AI works with prompts queued, and nothing held to release: stop what it is doing and
        # read the queue (Glenn, 2026-11-30). The server stops the turn and opens the next with every queued prompt.
        if (state["key"] == "Enter" and not state["text"].strip() and not state.get("held", False) and
                state.get("busy", False) and state.get("queued", 0) > 0):
            return [{"op": "take_queue"}]
        if config.get("hold_on_enter", False) and not state["text"].lstrip().startswith("/"):
            if state["key"] == "Command+Enter" or (state["key"] == "Enter" and not state["text"].strip()):
                return [{"op": "release"}]
            if state["key"] == "Enter":
                return [{"op": "hold"}]
        if state["key"] == "Enter":
            return [{"op": "send"}]
        if state["key"] == "Command+Enter":
            return [{"op": "queue"}]
    return []
