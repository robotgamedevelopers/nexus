"""Game Layer S3 (t-v2-one-commands): One canonical slash-command table read by window, server, and C++."""

# Ordered list of canonical slash commands. Every entry defines:
#   - answered: "window" | "server" (which side owns execution)
#   - op: canonical operation identifier that C++ switches on (never matching raw "/..." spellings)
#   - needs_model: False for all built-in Nexus commands (available even when out of credits or offline)
#   - listed: whether the command appears in /help (configuration commands /account and /secrets stay unlisted)
#   - help: ordered list of {"form": str, "desc": str, "listed": bool} rows for /help
SLASH_COMMAND_ORDER = [
    "/clear",
    "/compact",
    "/goal",
    "/stop",
    "/model",
    "/effort",
    "/select",
    "/logout",
    "/usage",
    "/agents",
    "/info",
    "/help",
    "/quiet",
    "/loud",
    "/restart",
    "/close",
    "/quit",
    "/account",
    "/secrets",
]

SLASH_COMMANDS = {
    "/clear": {
        "answered": "server",
        "op": "clear_conversation",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/clear", "desc": "Clear conversation", "listed": True}],
    },
    "/compact": {
        "answered": "server",
        "op": "compact_context",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/compact", "desc": "Compact conversation", "listed": True}],
    },
    "/goal": {
        "answered": "server",
        "op": "set_goal",
        "needs_model": False,
        "listed": True,
        "help": [
            {"form": "/goal <text>", "desc": "Set goal", "listed": True},
            {"form": "/goal", "desc": "Show goal", "listed": False},
            {"form": "/goal clear", "desc": "Clear goal", "listed": True},
        ],
    },
    "/stop": {
        "answered": "window",
        "op": "stop_ai",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/stop", "desc": "Stop AI", "listed": True}],
    },
    "/model": {
        "answered": "server",
        "op": "set_model",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/model <model> <effort>", "desc": "Switch model", "listed": True}],
    },
    "/effort": {
        "answered": "server",
        "op": "set_effort",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/effort <level>", "desc": "Set effort", "listed": True}],
    },
    "/select": {
        "answered": "window",
        "op": "select_account",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/select <email>", "desc": "Select account", "listed": True}],
    },
    "/logout": {
        "answered": "window",
        "op": "sign_out",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/logout", "desc": "Log out", "listed": True}],
    },
    "/usage": {
        "answered": "server",
        "op": "show_usage",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/usage", "desc": "Show usage", "listed": True}],
    },
    "/agents": {
        "answered": "server",
        "op": "show_agents",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/agents", "desc": "Show active agents", "listed": True}],
    },
    "/info": {
        "answered": "server",
        "op": "show_info",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/info", "desc": "Show info", "listed": True}],
    },
    "/help": {
        "answered": "window",
        "op": "show_help",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/help", "desc": "Show help", "listed": True}],
    },
    "/quiet": {
        "answered": "window",
        "op": "mute_sounds",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/quiet", "desc": "Mute sounds", "listed": True}],
    },
    "/loud": {
        "answered": "window",
        "op": "unmute_sounds",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/loud", "desc": "Unmute sounds", "listed": True}],
    },
    "/restart": {
        "answered": "window",
        "op": "restart_window",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/restart", "desc": "Restart window", "listed": True}],
    },
    "/close": {
        "answered": "window",
        "op": "close_session",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/close", "desc": "Close session", "listed": True}],
    },
    "/quit": {
        "answered": "window",
        "op": "quit_window",
        "needs_model": False,
        "listed": True,
        "help": [{"form": "/quit", "desc": "Quit window", "listed": True}],
    },
    "/account": {
        "answered": "window",
        "op": "manage_account",
        "needs_model": False,
        "listed": False,
        "help": [],
    },
    "/secrets": {
        "answered": "window",
        "op": "open_secrets",
        "needs_model": False,
        "listed": False,
        "help": [],
    },
}

# Removed commands: never forwarded to the AI; the person gets one plain redirect line.
REMOVED_COMMANDS = {
    "/switch": "Use /select <email>.",
    "/login": "Use /select <email>.",
}

def _merge_command_table(config_overrides = {}):
    merged = {}
    for name in SLASH_COMMANDS:
        merged[name] = SLASH_COMMANDS[name]
    if config_overrides:
        for raw_name in config_overrides:
            name = raw_name.strip().lower()
            if not name.startswith("/") or len(name) <= 1:
                continue
            ov = config_overrides[raw_name]
            base = merged.get(name, {
                "answered": "server",
                "op": name[1:],
                "needs_model": False,
                "listed": True,
                "help": [],
            })
            raw_ans = ov.get("answered", base["answered"])
            ans = raw_ans if raw_ans in ("server", "window") else base["answered"]
            merged[name] = {
                "answered": ans,
                "op": ov.get("op", base["op"]),
                "needs_model": ov.get("needs_model", base["needs_model"]),
                "listed": ov.get("listed", base["listed"]),
                "help": ov.get("help", base["help"]),
            }
    return merged

def resolve_slash_command(line, config_overrides = {}):
    """Resolve a user input line against the one canonical slash-command table."""
    trimmed = line.strip()
    if not trimmed.startswith("/"):
        return {"kind": "not_command"}
    sp = -1
    for sep in (" ", "\t", "\n", "\r"):
        idx = trimmed.find(sep)
        if idx >= 0 and (sp < 0 or idx < sp):
            sp = idx
    if sp >= 0:
        cmd = trimmed[:sp].lower()
        args = trimmed[sp + 1:].strip()
    else:
        cmd = trimmed.lower()
        args = ""
    if cmd in REMOVED_COMMANDS:
        return {
            "kind": "removed",
            "command": cmd,
            "message": REMOVED_COMMANDS[cmd],
        }
    table = _merge_command_table(config_overrides)
    if cmd not in table:
        return {
            "kind": "unknown",
            "command": cmd,
            "args": args,
        }
    spec = table[cmd]
    return {
        "kind": "command",
        "command": cmd,
        "answered": spec["answered"],
        "op": spec["op"],
        "needs_model": spec["needs_model"],
        "listed": spec["listed"],
        "args": args,
    }

def command_op(name, config_overrides = {}):
    """Return the canonical op string for a slash command, or empty string if unknown."""
    res = resolve_slash_command(name, config_overrides)
    if res["kind"] != "command":
        return ""
    return res["op"]

def is_server_command(name, config_overrides = {}):
    res = resolve_slash_command(name, config_overrides)
    return res["kind"] == "command" and res["answered"] == "server"

def is_window_command(name, config_overrides = {}):
    res = resolve_slash_command(name, config_overrides)
    return res["kind"] == "command" and res["answered"] == "window"

def list_help_rows(config_help_overrides = {}):
    """Return the ordered /help rows directly from the one canonical slash-command table."""
    rows = []
    for name in SLASH_COMMAND_ORDER:
        spec = SLASH_COMMANDS[name]
        if not spec["listed"]:
            continue
        for row in spec["help"]:
            if not row["listed"]:
                continue
            form = row["form"]
            desc = config_help_overrides.get(form, row["desc"]) if config_help_overrides else row["desc"]
            rows.append({
                "command": name,
                "op": spec["op"],
                "answered": spec["answered"],
                "form": form,
                "desc": desc,
            })
    return rows

def test_commands_table():
    r_out = resolve_slash_command("/logout")
    if r_out["kind"] != "command" or r_out["answered"] != "window" or r_out["op"] != "sign_out":
        fail("expected /logout -> window sign_out")
    r_mod = resolve_slash_command("  /MODEL fable high  ")
    if r_mod["kind"] != "command" or r_mod["answered"] != "server" or r_mod["op"] != "set_model" or r_mod["args"] != "fable high":
        fail("expected /MODEL fable high -> server set_model")
    r_sw = resolve_slash_command("/switch alice@example.org")
    if r_sw["kind"] != "removed" or r_sw["message"] != "Use /select <email>.":
        fail("expected /switch removed redirect")
    r_acc = resolve_slash_command("/account")
    if r_acc["kind"] != "command" or r_acc["op"] != "manage_account" or r_acc["listed"]:
        fail("expected /account unlisted window command")
    rows = list_help_rows()
    forms = [r["form"] for r in rows]
    if "/account" in forms or "/secrets" in forms or "/goal" in forms:
        fail("unlisted commands/forms leaked into /help")
    if "/model <model> <effort>" not in forms or "/logout" not in forms:
        fail("missing expected /help rows")
    r_nl = resolve_slash_command("/model\nfable high")
    if r_nl["kind"] != "command" or r_nl["op"] != "set_model" or r_nl["args"] != "fable high":
        fail("expected newline-delimited slash command to resolve")
    r_bare = resolve_slash_command("/", {"/": {"answered": "server", "op": "bogus"}})
    if r_bare["kind"] != "unknown":
        fail("bare / must not be accepted as a config override command")
    r_bad_ans = resolve_slash_command("/logout", {"/logout": {"answered": "bogus"}})
    if r_bad_ans["answered"] != "window":
        fail("invalid answered override must fall back to base answered")
