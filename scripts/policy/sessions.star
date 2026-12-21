"""Session naming and clean-state transitions for the server."""

def session_command(state, config):
    text = state.get("text", "").strip()
    words = text.split()
    if not words or words[0] != "/name":
        return None
    value = text[len("/name"):].strip()
    if value:
        return [{"op": "name", "text": "" if value == "clear" else value}]

    ui = config.get("ui_text", {})
    name = state.get("session_name", "")
    if not name or name == ui.get("session_new_prompt", "").strip():
        name = ui.get("session_unnamed", "new session")
    # Escape existing backslashes before introducing Markdown escapes.
    for char in ["\\", "`", "*", "_", "[", "]", "<", ">"]:
        name = name.replace(char, "\\" + char)
    return [{"op": "notice", "text": "**Name**\n" + name}]

def session_clean_after(prior_clean, made, changes):
    # Only the initial info record can mark a session clean.
    clean = prior_clean
    if made and changes and changes[0]["kind"] == "info":
        clean = changes[0].get("clean", False)
    for change in changes:
        kind = change["kind"]
        if kind in ["queue", "clear", "close", "load"]:
            return False
        if kind == "entry" and change["entry"] not in ["ai", "notice", "tool"]:
            return False
    return clean
