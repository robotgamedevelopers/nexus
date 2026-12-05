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

# A harness's own commands that buy usage, change a plan or turn paid extra usage on. nexus uses the extra usage or
# credits an account already has, and never buys them (Glenn, 2026-12-03: "Just don't allow *buying it* from inside nexus
# OK"): typed, one is answered here with a notice and never handed to the AI or its harness.
_PURCHASE_COMMANDS = ["/upgrade", "/extra-usage", "/buy", "/billing", "/subscribe", "/purchase", "/top-up", "/topup"]

def _command(state):
    words = state["text"].split()
    if words and words[0].lower() in _PURCHASE_COMMANDS:
        return [{"op": "notice", "text": "nexus never buys usage, changes a plan or turns extra usage on. Do that in the provider's own settings, outside nexus."}]
    # The server's rows of the command table (client/window.star _COMMANDS, docs/policy.md "The command table"): each
    # is answered here in every state, out of credits, signed out and mid-turn, and never handed to the AI.
    if not words or words[0] not in ["/clear", "/compact", "/model", "/effort", "/info", "/goal", "/name", "/usage"]:
        return None
    cmd = words[0]
    # /usage and /info answer with words after them too: they ask for nothing else (Glenn, 2026-12-01, of the
    # window's commands: "Please do not show me noise like this").
    if cmd == "/usage":
        lines = ["**Usage**"]
        rows = [row for row in state.get("usage", []) if row["active"]]
        if not rows:
            lines.append("No subscription bound")
        else:
            windows = {}
            models = []
            for row in rows:
                if row["percent"] >= 0:
                    minutes = row["minutes"]
                    label = row["model"] or {300: "5-hour", 10080: "Weekly", 43200: "Monthly", 0: "Included"}.get(minutes, str(minutes) + "-minute")
                    windows[label] = "%d%% left" % max(0, 100 - row["percent"])
                    if row["model"] and label not in models:
                        models.append(label)
            # Claude shows the weekly window and then each per-model window its answer carries, by whatever name it
            # arrives (today Fable): nothing is looked for by name, so a window Anthropic renames or adds still shows. Its
            # answer leaves a model's window out while the session runs another model (Glenn, 2026-12-01: "if you are
            # using Opus, it omits the fable measurement." "So if that happens, just omit the fable line entirely."): a
            # window with no reading has no row; it is not a measured zero.
            # Every row, for every harness, reads "<window> N% left": whatever a provider reports (used, remaining, a
            # count) is turned into percent left before it reaches here (Glenn, 2026-12-01: "Just make sure that we
            # consistently report (translating if need be) so that our language is always x% left").
            labels = ([label for label in ["Weekly"] if label in windows] + sorted(models)) if rows[0]["harness"] == "claude" else sorted(windows)
            lines += [_text(label) + " " + windows[label] for label in labels]
            if not labels:
                # Antigravity's ACP gives its tier and no quota (drivers/rpc backends.acp): it is said so, not
                # left to read as a reading that has not come yet.
                lines.append("Antigravity does not report usage" if rows[0]["harness"] == "antigravity" else "Unavailable")
            if state.get("credits_available", False) and any([row["percent"] >= 100 for row in rows]):
                lines.append("Using API Rate")
        return [{"op": "notice", "text": "\n".join(lines)}]
    if cmd == "/goal":
        text = state["text"].strip()[len(cmd):].strip()
        if not text:
            return [{"op": "goal"}]
        # "/goal clear" (Glenn, 2026-12-02: "don't duplicate /goal off/clear -- /goal clear"). "off" is no longer a form
        # anyone is shown; it still clears, unlisted, for a window from before that sends it for Command-Delete.
        return [{"op": "goal", "text": "" if text in ["clear", "off"] else text}]
    if cmd == "/name":
        # /name <words> names the session; /name alone clears its name (the harness's own, or the first prompt's,
        # shows again). The server keeps it (SessionInfo name).
        return [{"op": "name", "text": state["text"].strip()[len(cmd):].strip()}]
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
        identity = state.get("identity", {})
        model = model or identity.get("model") or "unreported"
        target = catalog.get("resolved", {}).get(model)
        email = state.get("account_email") or "email unavailable"
        repository = identity.get("repository") or "unreported"
        repo = _code(repository) if identity.get("repository") else _text(repository)
        if repository.startswith("https://") or repository.startswith("http://"):
            url = repository.replace(" ", "%20").replace("(", "%28").replace(")", "%29")
            repo = "[" + _text(repository) + "](" + url + ")"
        lines = [
            "- **AI:** " + _text(state["ai"]),
            # Plain words in plain text; code only for what is literally an identifier or a path, the model and the
            # directories (Glenn, 2026-12-03: "The /info page feels poorly laid out"). The window lays these rows out as
            # a grid (src/view.cpp sessionInfo, chat_markdown.h chatSessionInfo).
            "- **Harness:** " + _text(state.get("harness") or "unknown"),
            "- **Account:** " + _text(email) + " (" + _text(state.get("login_state") or "unknown") + ")",
            "- **Model:** " + _code(model) + (" → " + _code(target) if target and target != model else ""),
            "- **Effort:** " + _text(state.get("effort") or identity.get("effort") or catalog.get("default_efforts", {}).get(model) or "harness default"),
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
            # Silent by default: the gold goal bar going away is the signal (Glenn, 2026-12-02: "superfluous noise").
            return config.get("goal_stopped_text", "")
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
