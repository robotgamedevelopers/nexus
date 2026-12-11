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
    # The full id a choice resolves to selects that choice: Claude lists Fable as "claude-fable-5-2[1m]", its
    # 1M-context variant, resolving to "claude-fable-5-2", and `/model claude-fable-5-2` means it.
    for candidate in choices:
        if resolved.get(candidate) == name:
            return candidate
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

# /usage: the usage card, LOCKED (AGENTS.md, "The usage card"; owner, 2026-12-08: "This usage dialog is *NOT SUBJECT
# TO CHANGE*", "It is finished.", "LOCK THIS IN", "never change this again."). Every harness: one line, "Usage x% used".
# Claude alone: "Weekly x% used", and its per-model window ("Fable y% used") only when the provider supplied it.
# Nothing more: no lookup failure, no retry line, no context, tokens, cost or API-rate line. A percentage not known
# shows nothing; how the lookup ended is the server log's alone (server/usage_lookup.h). The window's card draws these
# lines under the "**Usage**" mark, which it never draws (src/view.cpp). Guarded by usage_card_unit and
# ais_functional_usage_card_*: a change here that fails them breaks the owner's lock.
def _usage_lines(rows):
    shown = [row for row in rows if row["active"] and row["percent"] >= 0]
    if not shown:
        return []
    if shown[0]["harness"] == "claude":
        weekly = [min(100, int(row["percent"])) for row in shown if not row["model"] and row["minutes"] == 10080]
        if not weekly:
            return []
        models = {}
        for row in shown:
            if row["model"]:
                models[row["model"]] = max(models.get(row["model"], 0), min(100, int(row["percent"])))
        return ["Weekly %d%% used" % max(weekly)] + [_text(name) + " %d%% used" % models[name] for name in sorted(models)]
    # Every other harness: the account's one figure, the most used of the windows its provider reported (the one that
    # runs out first).
    return ["Usage %d%% used" % max([min(100, int(row["percent"])) for row in shown])]

# /agents (Glenn, 2026-12-05: "Just let me go /agents and you print out how may you have", "group them into models",
# "for effort, I want you to have a column per-effort level", "totals at the bottom"): the agents the knight rider bar
# draws, the AI's own turn among them, as one table: a row per model, most agents first and then by name, so the order
# never changes between two asks; its count centred; a column per effort level some agent runs at, low to high, blank for
# none; and a Total row, its count highlighted (`==...==`, a table cell's highlight: chat_markdown.h ChatCell).
_AGENTS_WORDS = {
    "model": "Model",
    "agents": "Agents",
    "total": "Total",
    "unknown": "—",
    "none": "No agents at work",
}
_EFFORT_ORDER = ["none", "minimal", "low", "medium", "high", "xhigh", "max"]

def _short_model(name):
    # "claude-opus-5-5" is "Opus 5.5": its family, then its version; a date after it is left out. Other harnesses'
    # names are their own already ("gpt-5.5-codex", "grok-4").
    if name.endswith("[1m]"):
        name = name[:-4]
    if not name.startswith("claude-"):
        return name
    parts = name[len("claude-"):].split("-")
    words = [part for part in parts if not part.isdigit()]
    numbers = [part for part in parts if part.isdigit() and len(part) < 8]
    return " ".join([word.capitalize() for word in words] + ([".".join(numbers)] if numbers else []))

def _sum(values):
    total = 0
    for value in values:
        total += value
    return total

def _agents_table(state):
    words = _AGENTS_WORDS
    agents = state.get("agents", [])
    if not agents:
        return words["none"]
    catalog = state.get("catalog", {})
    resolved = catalog.get("resolved", {})
    order = [m for m in catalog.get("order", catalog.get("models", {}).keys()) if m != "default"]
    defaults = catalog.get("default_efforts", {})
    rows = {}
    levels = []
    for agent in agents:
        model = agent.get("model", "")
        effort = agent.get("effort", "")
        if model == "default" and order:
            model = order[0]
        if model and not effort:
            effort = defaults.get(model, "")
        name = _short_model(resolved.get(model) or model) if model else words["unknown"]
        level = effort or words["unknown"]
        row = rows.setdefault(name, {})
        row[level] = row.get(level, 0) + 1
        if level not in levels:
            levels.append(level)
    # Effort columns only when some agent's effort is known; then an unknown one has its own "—" column, last.
    known = [level for level in levels if level != words["unknown"]]
    columns = []
    if known:
        columns = [level for level in _EFFORT_ORDER if level in known] + sorted([level for level in known if level not in _EFFORT_ORDER])
        if words["unknown"] in levels:
            columns.append(words["unknown"])
    names = sorted(rows.keys(), key = lambda name: (-_sum(rows[name].values()), name))
    lines = ["| " + " | ".join([words["model"], words["agents"]] + columns) + " |",
             "|" + "|".join([":--", ":-:"] + [":-:" for _ in columns]) + "|"]
    for name in names:
        counts = rows[name]
        cells = [_text(name), str(_sum(counts.values()))] + [str(counts[level]) if counts.get(level, 0) else "" for level in columns]
        lines.append("| " + " | ".join(cells) + " |")
    totals = [_sum([rows[name].get(level, 0) for name in names]) for level in columns]
    total = ["**" + words["total"] + "**", "==**" + str(len(agents)) + "**=="] + ["**" + str(n) + "**" if n else "" for n in totals]
    lines.append("| " + " | ".join(total) + " |")
    return "\n".join(lines)

def _command(state, config):
    words = state["text"].split()
    # /close all (docs/merge.md; Glenn, 2026-12-08: "clears all sessions for the current AI", named "/close all"): every
    # session of this AI archived, never deleted, and one fresh session left. The window sends it; it never asks.
    if words == ["/close", "all"]:
        return [{"op": "close_all"}]
    if words and words[0].lower() in _PURCHASE_COMMANDS:
        return [{"op": "notice", "text": "nexus never buys usage, changes a plan or turns extra usage on. Do that in the provider's own settings, outside nexus."}]
    # The server's rows of the command table (client/window.star _COMMANDS, docs/policy.md "The command table"): each
    # is answered here in every state, out of credits, signed out and mid-turn, and never handed to the AI.
    if not words or words[0] not in ["/clear", "/compact", "/model", "/effort", "/info", "/goal", "/name", "/usage", "/agents", "/update", "/merge"]:
        return None
    cmd = words[0]
    if cmd == "/merge":
        # Every session of this AI made one (docs/merge.md; Glenn, 2026-12-08: "just want to merge them all"). It never
        # asks a question: the server decides, and says why in this session when it cannot.
        if len(words) != 1:
            return [{"op": "notice", "text": "Use /merge on its own: it merges every session of this AI into one."}]
        return [{"op": "merge"}]
    if cmd == "/update":
        if len(words) != 1:
            return [{"op": "notice", "text": "Use /update on its own to refresh all harnesses."}]
        return [{"op": "update_harness"}]
    if cmd == "/agents":
        return [{"op": "notice", "text": _agents_table(state)}]
    # /usage and /info answer with words after them too: they ask for nothing else (Glenn, 2026-12-01, of the
    # window's commands: "Please do not show me noise like this").
    if cmd == "/usage":
        # The locked usage card (_usage_lines above). Nothing known: no notice at all, and the hub logs it.
        lines = _usage_lines(state.get("usage", []))
        if not lines:
            return []
        return [{"op": "notice", "text": "\n".join(["**Usage**"] + lines)}]
    if cmd == "/goal":
        text = state["text"].strip()[len(cmd):].strip()
        if not text:
            return [{"op": "goal"}]
        # "/goal clear" (Glenn, 2026-12-02: "don't duplicate /goal off/clear -- /goal clear"). "off" is no longer a form
        # anyone is shown; it still clears, unlisted, for a window from before that sends it for Command-Delete.
        return [{"op": "goal", "text": "" if text in ["clear", "off"] else text}]
    if cmd == "/name":
        # /name <words> names the session and /name clear clears its name (the harness's own, or the first prompt's,
        # shows again), both silently; the server keeps it (SessionInfo name). "/name clear" mirrors "/goal clear"
        # (Glenn, 2026-12-02: "don't duplicate /goal off/clear -- /goal clear"), so no session can be named "clear".
        # /name alone changes nothing and answers with the name the session menu shows, the way /usage answers
        # (Glenn, 2026-12-05: "when I go "/name" without a name, I want you to just print out the name in a bubble.
        # Like for usage.").
        text = state["text"].strip()[len(cmd):].strip()
        if text == "clear":
            return [{"op": "name", "text": ""}]
        if text:
            return [{"op": "name", "text": text}]
        words = config.get("ui_text", {})
        name = state.get("session_name", "")
        # The prompt a window sends by itself to a session Command-N made names nothing (sync/tab_sessions.h).
        if name and name == words.get("session_new_prompt", "").strip():
            name = ""
        return [{"op": "notice", "text": "**Name**\n" + _text(name or words.get("session_unnamed", "new session"))}]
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
        shown_model = catalog.get("labels", {}).get(model) or model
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
            "- **Model:** " + _code(shown_model) + (" → " + _code(target) if target and target != shown_model else ""),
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
            # A row's label (the Claude driver's, only where rows of one version differ by context alone: "fable
            # (1M)") stands for its name.
            names = catalog.get("labels", {})
            labels = []
            for value in choices:
                target = targets.get(value)
                name = names.get(value) or value
                label = _code(name) + (" → " + _code(target) if target and target != name else "")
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
        # The setting bubbles (docs/policy.md "Setting bubbles"; Glenn, 2026-12-11: "When we actually switch to a new
        # model, can you show in blue with white bold text in a bubble", "And for effort level, the same", "Let's do:
        # 'Renamed to <name>' for /name"): the words are ui_text's, the window's too, which draws a notice that starts
        # with them as the blue bubble, one plain line (no Markdown, so nothing is escaped). A model as the catalog
        # names it ("claude-opus-5-5" is "Opus 5.5"); the harness's default where the session has none.
        if kind in ["model_switched", "effort_switched", "renamed"]:
            words = config.get("ui_text", {})
            if kind == "renamed":
                return words.get("session_renamed", "Renamed to {name}").replace("{name}", state.get("name", ""))
            if kind == "model_switched":
                model = state.get("value") or state.get("default_model") or ""
                name = _short_model(state.get("resolved") or model) if model else "default"
                return words.get("model_switched", "Switched to {model}").replace("{model}", name)
            effort = state.get("value") or state.get("default_effort") or "default"
            return words.get("effort_switched", "Effort is now {effort}").replace("{effort}", effort)
        if kind == "goal_stopped":
            # Silent by default: the gold goal bar going away is the signal (Glenn, 2026-12-02: "superfluous noise").
            return config.get("goal_stopped_text", "")
        if kind == "goal_status":
            return (config.get("goal_status_heading", "**Active goal** · every five minutes") + "\n\n" + _text(state["goal"])) if state.get("goal") else config.get("goal_empty_text", "No active goal. Use `/goal <text>` to send now and repeat every five minutes.")
        fail("Unknown notice kind: " + kind)
    if event == "new_session":
        return new_session(state, config)
    if event == "message":
        command = _command(state, config)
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
