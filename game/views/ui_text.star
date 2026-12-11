"""Game Layer S3 (t-v2-one-ui-text): Every person-facing sentence in one canonical ui_text table, none compiled into C++."""

# Canonical person-facing UI text catalog keyed by "<area>.<name>".
# Placeholders use "{name}" and are substituted by ui_format(key, params, overrides).
# Note: server refusals to AIs and board log lines stay outside ui_text (principle 2).
UI_TEXT = {
    # Sign-in feedback
    "sign_in.started": "Starting sign-in for {account}...",
    "sign_in.open_browser": "Finish signing in with your browser.",
    "sign_in.device_code": "Open {url} and enter code {code}.",
    "sign_in.completed": "Signed in as {account}.",
    "sign_in.cancelled": "Sign-in cancelled.",
    "sign_in.failed": "Sign-in failed: {reason}",
    "sign_in.already_signed_in": "Already signed in as {account}.",

    # Link cut & reconnect feedback
    "link_cut.reconnecting": "Connection lost. Reconnecting...",
    "link_cut.offline_banner": "Disconnected from server ({age}).",
    "link_cut.version_mismatch": "Server and window versions do not match: {detail}",
    "link_cut.restored": "Reconnected to server.",

    # Sign-out gates (one canonical gate returning one key)
    "sign_out_blocked.turn_running": "Cannot log out while {ai} is answering. Stop the turn first.",
    "sign_out_blocked.signing_in": "Cannot log out while a sign-in is in progress.",
    "sign_out_blocked.held_processes": "Cannot log out while {count} background task(s) are running.",
    "sign_out_blocked.unsaved_draft": "Finish or clear your pending message before logging out.",

    # Attachments
    "attachments.too_large": "Attachment '{name}' exceeds the {limit} size limit.",
    "attachments.unsupported_type": "Attachment '{name}' has an unsupported format.",
    "attachments.read_failed": "Could not read attachment '{name}'.",
    "attachments.limit_reached": "Maximum of {limit} attachments per message reached.",
    "attachments.added": "Attached '{name}'.",

    # Sessions
    "sessions.created": "Opened session '{name}'.",
    "sessions.closed": "Closed session '{name}'.",
    "sessions.reopened": "Reopened session '{name}'.",
    "sessions.not_found": "Session '{name}' was not found.",
    "sessions.renamed": "Renamed session to '{name}'.",
    "sessions.archived": "Archived session '{name}'.",

    # Archive / close confirmation dialog
    "archive_confirm.title": "Archive session?",
    "archive_confirm.question": "Archive '{name}' and close its tab?",
    "archive_confirm.yes": "Yes, archive",
    "archive_confirm.no": "Cancel",

    # Terminals
    "terminals.exited": "Terminal exited with status {code}.",
    "terminals.restarted": "Terminal restarted.",
    "terminals.disconnected": "Terminal disconnected.",
}

def ui_format(key, params = {}, overrides = {}):
    """Format a canonical ui_text key with {placeholder} substitution and optional fork overrides."""
    tmpl = None
    if overrides and key in overrides:
        tmpl = overrides[key]
    elif key in UI_TEXT:
        tmpl = UI_TEXT[key]
    if tmpl == None:
        return ""
    out = tmpl
    if params:
        for k in params:
            token = "{" + str(k) + "}"
            out = out.replace(token, str(params[k]))
    return out

def resolve_ui_text(key, params = {}, overrides = {}):
    """Structured lookup returning {ok, key, text} so C++ never falls back to compiled prose."""
    has_key = (overrides and key in overrides) or (key in UI_TEXT)
    if not has_key:
        return {"ok": False, "key": key, "text": ""}
    return {"ok": True, "key": key, "text": ui_format(key, params, overrides)}

def sign_out_blocked_key(state = {}):
    """Single canonical sign-out gate returning the blocking ui_text key, or empty string when allowed."""
    if state.get("signing_in", False):
        return "sign_out_blocked.signing_in"
    if state.get("turn_running", False):
        return "sign_out_blocked.turn_running"
    if state.get("held_processes", 0) > 0:
        return "sign_out_blocked.held_processes"
    if state.get("unsaved_draft", False):
        return "sign_out_blocked.unsaved_draft"
    return ""

def sign_out_blocked_message(state = {}, overrides = {}):
    """Return {blocked, key, text} for the single canonical sign-out gate."""
    key = sign_out_blocked_key(state)
    if not key:
        return {"blocked": False, "key": "", "text": ""}
    params = {
        "ai": state.get("ai", "AI"),
        "count": state.get("held_processes", 0),
    }
    return {"blocked": True, "key": key, "text": ui_format(key, params, overrides)}

def test_ui_text_table():
    s1 = ui_format("sign_in.completed", {"account": "user@example.org"})
    if s1 != "Signed in as user@example.org.":
        fail("unexpected sign_in.completed: " + s1)
    s2 = ui_format("archive_confirm.question", {"name": "main"})
    if s2 != "Archive 'main' and close its tab?":
        fail("unexpected archive_confirm.question: " + s2)
    b1 = sign_out_blocked_message({"turn_running": True, "ai": "assistant"})
    if not b1["blocked"] or b1["key"] != "sign_out_blocked.turn_running" or "assistant" not in b1["text"]:
        fail("unexpected sign_out_blocked turn_running")
    b2 = sign_out_blocked_message({})
    if b2["blocked"] or b2["key"] != "":
        fail("expected unblocked sign-out when idle")
    miss = resolve_ui_text("nonexistent.key")
    if miss["ok"]:
        fail("unknown ui_text key must fail closed")
