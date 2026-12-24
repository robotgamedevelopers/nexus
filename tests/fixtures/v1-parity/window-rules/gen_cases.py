#!/usr/bin/env python3
"""Writes cases.json: the window states v1.0.80's rules are asked about. No answer is written here: expected.json is
recorded from v1's own files by app_window_rules_test --record (README.md)."""
import json
import pathlib

CASES = []


def case(name, event, state, layer=None, full=False):
    CASES.append({"id": name, "event": event, "state": state, "layer": layer or {}, **({"full": True} if full else {})})


CATALOG = {
    "order": ["opus", "fable", "sonnet", "haiku", "default"],
    "models": {"opus": ["low", "medium", "high"], "fable": ["low", "high"], "sonnet": ["low", "high"], "haiku": []},
    "resolved": {"opus": "claude-opus-5-5", "fable": "claude-fable-5-2", "sonnet": "sonnet"},
    "labels": {"fable": "fable (1M)"},
    "default_efforts": {"opus": "medium"},
}
TABS = [
    {"kind": "dashboard", "label": "sprint", "group": "", "type": ""},
    {"kind": "ai", "label": "ada", "group": "", "type": ""},
    {"kind": "ai", "label": "bea", "group": "", "type": ""},
    {"kind": "terminal", "label": "shell", "group": "", "type": ""},
]
ACCOUNTS = [{"name": "a1", "label": "ada@example.test"}, {"name": "a2", "label": "bea@example.test"}]
CLOCK = {"weekday": 5, "day": 27, "month": 11, "year": 2026, "hour": 10, "minute": 5, "second": 9}


def ui(**changes):
    base = {
        "tabs": TABS, "draft": "", "dismissed": False, "goal_active": False, "help_visible": False,
        "output_focused": False, "logout": False, "ai_selection": False, "find_open": False, "idiom": "desktop",
        "catalog": CATALOG, "model": "opus", "effort": "high", "accounts": ACCOUNTS, "current": "a1",
        "signed_in_accounts": ["a1", "a2"], "login_accounts": ["ada@example.test", "bea@example.test"], "clock": CLOCK,
    }
    base.update(changes)
    return base


def state(tab="ai", **changes):
    base = {
        "tab": tab, "type": "", "group": "", "prompt_open": tab == "ai", "has_status": False, "active_tab": 1,
        "tab_count": 4, "account_picker_open": False, "needs_sign_in": False, "platform": "macos",
        "limit_offer": None, "sign_in_account": None, "ui": ui(),
    }
    base.update(changes)
    return base


# Every tab, platform and end of the row.
case("ai", "window", state(), full=True)
for tab in ["dashboard", "terminal", "empty"]:
    case(tab, "window", state(tab))
for at in [0, 3]:
    case("row-end-%d" % at, "window", state(active_tab=at))
case("no-tabs-connecting", "window", state("empty", tab_count=0, has_status=True, ui=ui(tabs=[])))
case("ai-status-no-prompt", "window", state(prompt_open=False, has_status=True))
for platform in ["linux", "windows"]:
    case("ai-" + platform, "window", state(platform=platform))
    case("mac-mode-off-" + platform, "window", state(platform=platform), {"ui_flags": {"mac_mode": False}})
case("mac-mode-off-macos", "window", state(), {"ui_flags": {"mac_mode": False}})

# The pickers and what a draft binds.
for kind in ["model", "effort", "load"]:
    case("picker-" + kind, "window", state(ui=ui(choice_kind=kind)))
case("picker-model-last", "window", state(ui=ui(choice_kind="model", choice_value="haiku")))
case("picker-model-no-wrap", "window", state(ui=ui(choice_kind="model", choice_value="haiku")), {"ui_flags": {"selector_wrap": False}})
case("picker-effort-none", "window", state(ui=ui(choice_kind="effort", model="haiku")))
case("picker-effort-default", "window", state(ui=ui(choice_kind="effort", effort="")))
case("picker-no-catalog", "window", state(ui=ui(choice_kind="model", catalog={})))
ROWS = [{"id": "31", "label": "Tune the solver"}, {"id": "30", "label": "Read the log"}]
case("load-rows", "window", state(ui=ui(choice_kind="load", archived=ROWS, choice_value="30")))
case("load-rows-end", "window", state(ui=ui(choice_kind="load", archived=ROWS, choice_value="30", archived_end=True)))
case("load-empty", "window", state(ui=ui(choice_kind="load", archived=[], archived_end=True)))
case("load-failed", "window", state(ui=ui(choice_kind="load", archived=[], archived_end=True, archived_failed=True)))
for n, draft in enumerate([
        "half a thought", "/", "/model", "/model ", "/model o", "/model opus", "/model opus ", "/model opus l", "/model zz",
        "/effort", "/effort ", "/effort hi", "/effort high", "/account", "/account ", "/account b", "/logout", "/info",
        "/info now", "/usr/local", " /model"]):
    case("draft-%02d" % n, "window", state(ui=ui(draft=draft)))
    if draft.startswith("/account") or draft == "/model":
        case("draft-%02d-signed-out" % n, "window", state(needs_sign_in=True, ui=ui(draft=draft)))

# Accounts: the card signed out, dismissed, and the open picker.
case("signed-out", "window", state(needs_sign_in=True))
case("signed-out-second", "window", state(needs_sign_in=True, ui=ui(highlighted="a2")))
case("signed-out-dismissed", "window", state(needs_sign_in=True, ui=ui(dismissed=True)))
case("signed-out-help", "window", state(needs_sign_in=True, ui=ui(dismissed=True, help_visible=True)))
case("signed-out-no-prompt", "window", state(needs_sign_in=True, prompt_open=False))
case("account-picker", "window", state(account_picker_open=True, ui=ui(highlighted="a2")))
case("account-picker-classic", "window", state(account_picker_open=True), {"centered_account_menu": False})
case("account-keys", "window", state(), {
    "account_switch_keys": {"ArrowUp": -1, "ArrowDown": 1}, "account_shortcuts": {"Command+Y": "status"},
    "account_picker_shortcuts": {"Command+U": "next", "Command+I": "open"}})
case("account-keys-with-a-draft", "window", state(ui=ui(draft="x")), {"account_switch_keys": {"ArrowUp": -1}})

# A selected reply, find, a goal, the out-of-credits offer.
case("selection", "window", state(ui=ui(ai_selection=True)))
case("selection-over-account", "window", state(ui=ui(ai_selection=True, draft="/account")))
case("find-open", "window", state(ui=ui(find_open=True)))
case("find-open-account-keys", "window", state(ui=ui(find_open=True)), {"account_switch_keys": {"ArrowUp": -1}})
case("goal", "window", state(prompt_open=False, ui=ui(goal_active=True)))
for name, account, model, connected, waiting in [
        ("both", "bea", "opus", True, False), ("account", "bea", None, True, False), ("model", None, "sonnet", True, False),
        ("none", None, None, True, False), ("offline", "bea", "opus", False, False), ("chosen", "bea", "opus", True, True)]:
    offer = {"account": account, "model": model, "connected": connected, "waiting": waiting}
    case("limit-" + name, "window", state(limit_offer=offer))
case("limit-linux", "window", state(platform="linux", limit_offer={"account": "bea", "model": "opus", "connected": True, "waiting": False}))

# The phone.
for menu in [True, False]:
    case("phone-%s" % ("list" if menu else "tab"), "window",
         state(has_status=True, ui=ui(idiom="phone", menu=menu, terminals=menu)))

# What a person's layer changes.
case("rebound", "window", state(), {"window_keys": {"Command+J": "next_session", "Command+K": "tab_3", "Command+B": "nothing", "Command+P": "close_tab"}})
case("no-wrap-at-ends", "window", state(active_tab=0), {"tab_navigation_wrap": False})
case("hide-and-reload", "window", state("dashboard"), {"hide_mode_keys": ["Command+Y"], "reload_dashboard_keys": ["Command+R"]})
case("settings", "window", state(), {
    "clock": {"format": "{weekday} {year} {hour24}:{minute}:{second}"}, "modals": {"logout": {"title": "Out?"}, "mine": {"title": "Mine"}},
    "account_menu": {"join": False}, "prompt_style": {"caret_hold": 0, "caret_bottom_hold": 0}, "tab_labels": {"dashboard": "Board"},
    "repeating_keys": ["Command+ArrowLeft"], "session_menu_passes": [], "terminal_undo_close_seconds": 5, "ui_text": {"sign_out_title": "Leave"},
    "transcript_style": {"reply_measure": 80, "scanner_motion": "linear"}, "prompt_commands": ["info"]}, full=True)
case("clock-hidden", "window", state(), {"clock": {"visible": False}})
case("clock-night", "window", state(ui=ui(clock=dict(CLOCK, hour=0, minute=30))))
PLUGIN = [{"id": "notes", "title": "Notes", "group": "tools", "open": "Command+O", "close": "Command+Shift+O", "invoke": "Command+R", "label": "Notes!"}]
case("tab-type", "window", state("extension", type="notes"), {"tab_types": PLUGIN})
case("tab-type-gone", "window", state("extension", type="old"), {"tab_types": PLUGIN})
case("tab-groups", "window", state(), {"tab_groups": [{"id": "all", "types": ["ai", "terminal"], "closable": True, "accepts_from": ["dashboards"]}]})

# What a send key does: the LOCKED table and every command, over each key and state.
TEXTS = [
    "", "  \n", "more", "/usr/local is full", " /tmp/x", "hello /switch", "/info", "/info please", "/usage", "/agents", "/update",
    "/model", "/model opus high", "/effort low", "/goal ship it", "/goal clear", "/name", "/name the big one", "/compact", "/clear",
    "/help", "/help me", "/restart", "/restart now", "/quiet", "/quiet on", "/quiet off", "/quiet x", "/loud", "/loud x",
    "/stop", "/stop now", "/stop all", "/load", "/load x", "/quit", "/quit x", "/new", "/new  the  big one", "/merge", "/merge x",
    "/terminal", "/terminal x", "/close", "/close all", "/close confirm", "/close x", "/logout", "/logout ", "/logout x",
    "/secrets", "/secrets NAME", "/account", "/account a@example.test", "/select", "/select x", "/switch", "/login a b", "/newer things",
]
KEYS = {"E": "Enter", "C": "Command+Enter", "F": "Command+Shift+Enter", "X": "Tab"}
for n, text in enumerate(TEXTS):
    for k, key in KEYS.items():
        for busy in [False, True]:
            for queued in [0, 2]:
                for held in [False, True]:
                    if (busy, queued, held) not in [(False, 0, False), (True, 2, True)] and n > 5:
                        continue   # a command does not read them; the table's rows do
                    name = "send-%02d-%s-%s%d%s" % (n, k, "b" if busy else "i", queued, "h" if held else "-")
                    case(name, "prompt_key", {"key": key, "text": text, "busy": busy, "queued": queued, "held": held})
for key in ["Enter", "Command+Enter", "Command+Shift+Enter"]:
    for text in ["", "more", "/info"]:
        case("no-hold-%s-%s" % (key, text), "prompt_key", {"key": key, "text": text, "held": False}, {"hold_on_enter": False})
case("close-reworded", "prompt_key", {"key": "Enter", "text": "/bye"}, {"close_session": {"confirm": "/bye"}})
case("fork-commands", "prompt_key", {"key": "Enter", "text": "/info"}, {"prompt_commands": ["/mine"]})

# The help sheet, and the small answers.
case("help-macos", "help", {"platform": "macos", "version": "1.0.80"}, full=True)
case("help-linux", "help", {"platform": "linux", "version": ""})
case("help-windows-mac-mode-off", "help", {"platform": "windows"}, {"ui_flags": {"mac_mode": False}})
case("help-unlisted", "help", {}, {"help": {"unlisted": []}})
case("help-changed", "help", {"version": "2"}, {
    "help": {"title": "Keys", "version_format": "", "intro": "Hi", "close_text": "Shut", "dim": 0.2, "banner": True, "more_title": "Rest",
             "groups": [{"title": "One", "items": ["stop", "/help"]}], "layout": {"max_columns": 1}, "colors": {"key": "#ffffff"},
             "key_names": {"Command": "Cmd "}},
    "window_keys": {"Command+K": "stop", "Command+1": "tab_1"}, "command_help": {"/help": "Get help", "/mine": "Mine"},
    "hold_on_enter": False, "tab_types": PLUGIN, "account_shortcuts": {"Command+Y": "status"},
    "account_picker_shortcuts": {"Command+U": "open"}, "account_switch_keys": {"Command+Shift+ArrowUp": -1},
    "overlay_hotkey": {"modifiers": "Control", "code": "KeyJ"}, "reload_dashboard_keys": ["Command+R"]})
for event in ["quote_width", "quote_marks", "overlay", "lock", "nothing"]:
    case("answer-" + event, event, {})
case("answer-changed", "lock", {}, {"lock_idle_minutes": 3})

ids = [c["id"] for c in CASES]
assert len(ids) == len(set(ids)), "a case id is used twice"
path = pathlib.Path(__file__).with_name("cases.json")
path.write_text("[\n" + ",\n".join(json.dumps(c, ensure_ascii=False, sort_keys=True) for c in CASES) + "\n]\n", encoding="utf-8")
print(len(CASES), "cases")
