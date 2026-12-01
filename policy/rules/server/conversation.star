"""Server application for a submitted conversation message."""

load("server/sessions.star", "new_session")

def _text(value):
    for char in ["\\", "`", "*", "_", "[", "]", "<", ">"]:
        value = value.replace(char, "\\" + char)
    return value

def _code(value):
    longest = 0
    run = 0
    for char in value.elems():
        run = run + 1 if char == "`" else 0
        longest = max(longest, run)
    fence = "`" * (longest + 1)
    return fence + " " + value + " " + fence

def _model_parts(name):
    for sep in [".", "_", "/", ":"]:
        name = name.replace(sep, "-")
    return name.lower().split("-")

def _family_model(name, choices, resolved):
    if name in choices:
        return name
    best = None
    latest = []
    for candidate in choices:
        parts = _model_parts(resolved.get(candidate) or candidate)
        if name.lower() not in parts:
            continue
        version = [int(part) for part in parts if part and part.isdigit()]
        if best == None or version > latest:
            best = candidate
            latest = version
    return best

# What an AI is told, in the turn, after its harness compacted its context mid-task: what it sees of the conversation is
# then a summary, and an AI that reads its own instructions afresh starts over as if the session were new, introducing
# itself in the middle of its work. One line, the same for every harness; it goes into the turn the server holds open
# (a steer that shows nothing), as the server's other words to the AI do: the wake that opens a turn for finished
# sub-agents, and the line that asks an interrupted AI to go on.
COMPACTION_NOTE = ("[nexus: your context was just compacted, in the middle of your current task. Carry on with that " +
                   "task from where you were; do not introduce yourself or start the session over.]")

def compaction(context, config):
    """The compaction note, and for context["harness"] the harness's limits from config.json "compaction": its own
    auto-compaction size in tokens (auto_compact_tokens) and the share of its window past which the driver compacts at
    the start of the next turn rather than mid-turn (boundary_percent); 0 leaves the harness's own."""
    limits = config.get("compaction", {}).get(context.get("harness", ""), {})
    return {
        "note": config.get("compaction_note", COMPACTION_NOTE),
        "auto_compact_tokens": limits.get("auto_compact_tokens", 0),
        "boundary_percent": limits.get("boundary_percent", 0),
    }

def _command(state):
    words = state["text"].split()
    # The server's rows of the command table (client/window.star _COMMANDS, docs/policy.md "The command table"): each
    # is answered here in every state, out of credits, signed out and mid-turn, and never handed to the AI.
    if not words or words[0] not in ["/clear", "/compact", "/model", "/effort", "/info", "/goal", "/usage"]:
        return None
    cmd = words[0]
    if cmd == "/usage":
        if len(words) != 1:
            return [{"op": "notice", "text": "Use /usage on its own."}]
        lines = ["**Usage**"]
        rows = [row for row in state.get("usage", []) if row["active"]]
        if not rows:
            lines.append("No subscription bound")
        else:
            windows = {}
            for row in rows:
                if row["percent"] >= 0:
                    minutes = row["minutes"]
                    label = row["model"] or {300: "5-hour", 10080: "Weekly", 0: "Included"}.get(minutes, str(minutes) + "-minute")
                    windows[label] = "%d%% left" % max(0, 100 - row["percent"])
            labels = ["Weekly", "Fable"] if rows[0]["harness"] == "claude" else sorted(windows)
            lines += [_text(label) + " " + windows.get(label, "unavailable") for label in labels]
            if not labels:
                lines.append("Unavailable")
            if state.get("credits_available", False) and any([row["percent"] >= 100 for row in rows]):
                lines.append("Using API Rate")
        return [{"op": "notice", "text": "\n".join(lines)}]
    if cmd == "/goal":
        text = state["text"].strip()[len(cmd):].strip()
        if not text:
            return [{"op": "goal"}]
        return [{"op": "goal", "text": "" if text in ["off", "clear"] else text}]
    if cmd in ["/clear", "/compact"]:
        if len(words) == 1:
            return [{"op": "clear_context" if cmd == "/clear" else "compact_context"}]
        return [{"op": "notice", "text": "Use " + cmd + " on its own."}]
    catalog = state.get("catalog", {})
    models = catalog.get("models", {})
    order = [m for m in catalog.get("order", models.keys()) if m in models and m != "default"]
    model = state.get("model")
    if not model or model == "default":
        model = order[0] if order else ""
    if cmd == "/info":
        if len(words) != 1:
            return [{"op": "notice", "text": "Use /info on its own."}]
        identity = state.get("identity", {})
        model = model or identity.get("model") or "unreported"
        target = catalog.get("resolved", {}).get(model)
        email = state.get("account_email") or "email unavailable"
        repository = identity.get("repository") or "unreported"
        repo = _code(repository)
        if repository.startswith("https://") or repository.startswith("http://"):
            url = repository.replace(" ", "%20").replace("(", "%28").replace(")", "%29")
            repo = "[" + _text(repository) + "](" + url + ")"
        lines = [
            "- **AI:** " + _text(state["ai"]),
            "- **Harness:** " + _code(state.get("harness") or "unknown"),
            "- **Account:** " + _code(email) + " (" + _text(state.get("login_state") or "unknown") + ")",
            "- **Model:** " + _code(model) + (" → " + _code(target) if target and target != model else ""),
            "- **Effort:** " + _code(state.get("effort") or identity.get("effort") or catalog.get("default_efforts", {}).get(model) or "harness default"),
            "- **Repository:** " + repo,
        ]
        if identity.get("pronouns"):
            lines.insert(1, "- **Pronouns:** " + _text(identity["pronouns"]))
        dirs = identity.get("directories", [])
        lines += ["", "**Working directories**", ""]
        lines += ["- " + _code(path) for path in dirs] if dirs else ["Unreported"]
        return [{"op": "notice", "text": "**Session info**\n\n" + "\n".join(lines)}]
    choices = order if cmd == "/model" else models.get(model, [])
    current = model if cmd == "/model" else state.get("effort", "")
    harness = state.get("harness") or "this harness"
    if not choices and cmd == "/effort" and model in models:
        return [{"op": "notice", "text": model + " has no effort levels in " + harness + "; it runs at the model's own."}]
    if not choices:
        return [{"op": "notice", "text": "No " + cmd[1:] + " choices reported by " + harness + "."}]
    if len(words) == 1:
        if cmd == "/model":
            targets = catalog.get("resolved", {})
            labels = []
            for value in choices:
                target = targets.get(value)
                label = _code(value) + (" → " + _code(target) if target and target != value else "")
                labels.append("- " + label + (" **(current)**" if value == current else ""))
            return [{"op": "notice", "text": "**Models**\n\n" + "\n".join(labels)}]
        return [{"op": "notice", "text": "**Effort levels**\n\n" + "\n".join(["- " + _code(v) + (" **(current)**" if v == current else "") for v in choices])}]
    if cmd == "/model" and len(words) in [2, 3]:
        selected = _family_model(words[1], choices, catalog.get("resolved", {}))
        if selected:
            words = [cmd, selected] + words[2:]
    if cmd == "/model" and len(words) == 3 and words[1] in models:
        efforts = models[words[1]]
        if not efforts:
            return [{"op": "notice", "text": words[1] + " has no effort levels in " + harness + "; use /model " + words[1] + " on its own."}]
        if words[2] not in efforts:
            return [{"op": "notice", "text": "Available effort levels for " + words[1] + ": " + ", ".join(efforts) + "."}]
        return [{"op": "set_model", "text": words[1], "effort": words[2]}]
    if len(words) != 2 or words[1] not in choices:
        # Never swallowed (Glenn, 2026-11-30: "/model was eaten again"): what was typed, refused, with the choices.
        typed = " ".join(words[1:])
        what = "model" if cmd == "/model" else "effort level for " + model
        return [{"op": "notice", "text": "Unknown " + what + " " + _code(typed) + ". The choices: " +
                 ", ".join([_code(v) for v in choices]) + "."}]
    return [{"op": "set_" + cmd[1:], "text": words[1]}]

def handle(event, state, config):
    if event == "notice":
        kind = state["kind"]
        if kind == "driver_error":
            # A driver's error in plain words (src/server/driver_messages.h): the id's sentence, naming the AI and
            # its harness. The technical text follows it in the transcript, one click away.
            messages = config.get("driver_messages", {})
            template = messages.get(state["id"]) or messages.get("unrecognized") or "{AI}'s {harness} reported a problem."
            ai = state["ai"]
            names = config.get("harness_names", {})
            harness = names.get(state.get("harness_id", ""), state["harness"])
            text = template.replace("{AI}", ai[:1].upper() + ai[1:]).replace("{ai}", ai)
            text = text.replace("{harness}", harness).replace("{cause}", _text(state.get("cause", "")))
            return text[:1].upper() + text[1:]
        if kind == "goal_stopped":
            return config.get("goal_stopped_text", "Goal stopped.")
        if kind == "goal_status":
            return (config.get("goal_status_heading", "**Active goal** · every five minutes") + "\n\n" + _text(state["goal"])) if state.get("goal") else config.get("goal_empty_text", "No active goal. Use `/goal <text>` to send now and repeat every five minutes.")
        fail("Unknown notice kind: " + kind)
    if event == "new_session":
        return new_session(state, config)
    if event == "message":
        command = _command(state)
        if command != None:
            return command
        service = config.get("services", {}).get(state["ai"])
        if service:
            if "native" in service:
                return [{"op": "native", "name": service["native"]}]
            fail("Unknown service handler for " + state["ai"])
        # The text argument defaults to the submitted text. A fork can inspect it,
        # transform it, attach notices, or choose to queue against live session state.
        return [{"op": state["intent"]}]
    return []
