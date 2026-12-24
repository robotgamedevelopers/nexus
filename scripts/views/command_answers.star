"""What nexus answers to the person's /info, /agents, /compact and /update (v1.0.80 policy/rules/server/conversation.star
_command and _agents_table; src/sync/hub.cpp Hub::applyMessage for the AI's own model and effort)."""

load("scripts/views/model_names.star", "catalog_labels")

# Of what the conversation's harness holds, only a quiet one can be put aside.
COMPACT_BUSY = "Finish or stop the current work before changing its context."

UPDATE_ASKED = "Requesting a refresh for all harnesses."
UPDATE_DUE = "All harnesses are due. The next session on each will check its binary and model list."
UPDATE_FAILED = "Could not schedule the global refresh: "
UPDATE_NONE = "Harness updates are unavailable on this server."

AGENTS_WORDS = {
    "model": "Model",
    "agents": "Agents",
    "total": "Total",
    "unknown": "—",
    "none": "No agents at work",
}
EFFORT_ORDER = ["none", "minimal", "low", "medium", "high", "xhigh", "max"]

INFO_TITLE = "Session info"
DIRECTORIES_TITLE = "Working directories"

LOGIN = {"in": "signed in", "out": "signed out", "unconfirmed": "unconfirmed"}

COMPACT_STARTING = "This session is being restarted: /compact works once it is ready."

def compact_not_now(starting):
    return COMPACT_STARTING if starting else COMPACT_BUSY

def update_answers(asked, failed):
    """The lines /update leaves: `asked`, whether this server updates harnesses; `failed`, why it could not take it."""
    if not asked:
        return [UPDATE_NONE]
    return [UPDATE_ASKED, UPDATE_FAILED + failed if failed else UPDATE_DUE]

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

def _offered(catalog):
    """The names a session can be set to, the harness's own order."""
    models = catalog.get("models", {})
    return [m for m in catalog.get("order", models.keys()) if m in models and m != "default"]

def _chosen(value):
    return "" if value in ["default", "selected"] else value

def session_info(state):
    """/info's card. `state`: "ai", "harness", "model", "effort", "account_email", "login" ("in", "out" or "unconfirmed"; "" with no
    account), "catalog" (a model_catalog fact, {} with none) and "identity": "pronouns",
    "repository" and "directories", each empty when not known. The window lays the rows out as a grid."""
    catalog = state["catalog"]
    identity = state["identity"]
    order = _offered(catalog)
    model = state["model"]
    if not model or model == "default":
        model = order[0] if order else ""
    model = model or "unreported"
    target = catalog.get("resolved", {}).get(model)
    shown_model = catalog_labels(catalog).get(model) or model
    repository = identity["repository"]
    if repository.startswith("https://") or repository.startswith("http://"):
        url = repository.replace(" ", "%20").replace("(", "%28").replace(")", "%29")
        repo = "[" + _text(repository) + "](" + url + ")"
    else:
        repo = _code(repository) if repository else "unreported"
    lines = [
        "- **AI:** " + _text(state["ai"]),
        "- **Harness:** " + _text(state["harness"] or "unknown"),
        "- **Account:** " + _text(state["account_email"] or "email unavailable") + " (" + LOGIN.get(state["login"], "unknown") + ")",
        "- **Model:** " + _code(shown_model) + (" → " + _code(target) if target and target != shown_model else ""),
        "- **Effort:** " + _text(state["effort"] or catalog.get("default_efforts", {}).get(model) or "harness default"),
        "- **Repository:** " + repo,
    ]
    if identity["pronouns"]:
        lines.insert(1, "- **Pronouns:** " + _text(identity["pronouns"]))
    dirs = identity["directories"]
    lines += ["", "**" + DIRECTORIES_TITLE + "**", ""]
    lines += ["- " + _code(path) for path in dirs] if dirs else ["Unreported"]
    return "**" + INFO_TITLE + "**\n\n" + "\n".join(lines)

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

def _own_run(state):
    """The model and effort of the AI's own turn: the session's, else what its harness runs with none chosen."""
    catalog = state["catalog"]
    models = catalog.get("models", {})
    order = _offered(catalog)
    model = _chosen(state["model"]) or (order[0] if order else "")
    if model and order and model not in models and model.isalpha():
        # A family alone ("gemini"): its first in the harness's order.
        family = [name for name in order if name.startswith(model + "-")]
        model = family[0] if family else model
    effort = _chosen(state["effort"]) or _chosen(catalog.get("default_efforts", {}).get(model, ""))
    if not effort and state["harness"] in ["muse", "antigravity"] and "high" in models.get(model, []):
        effort = "high"
    if not effort and state["harness"] == "muse" and model.startswith("muse-"):
        effort = "high"
    return [model, effort]

def _sum(values):
    total = 0
    for value in values:
        total += value
    return total

def agents_table(state):
    """/agents: the agents the bar draws, the AI's own turn among them, as one table: a row per model, most agents first
    and then by name, so the order never changes between two asks; its count centred; a column per effort level some
    agent runs at, low to high, blank for none; and a Total row, its count highlighted. `state`: "harness", "model",
    "effort", "catalog", "own" (1 while its turn is open, else 0), "children" (how many) and "runs": [model, effort] of
    each child its harness named."""
    words = AGENTS_WORDS
    total = state["own"] + state["children"]
    if not total:
        return words["none"]
    catalog = state["catalog"]
    resolved = catalog.get("resolved", {})
    order = [m for m in catalog.get("order", catalog.get("models", {}).keys()) if m != "default"]
    defaults = catalog.get("default_efforts", {})
    runs = state["runs"][:state["children"]]
    counted = [(_own_run(state), state["own"])] + [(run, 1) for run in runs] + [(["", ""], state["children"] - len(runs))]
    rows = {}
    levels = []
    for (model, effort), count in counted:
        if not count:
            continue
        if model == "default" and order:
            model = order[0]
        if model and not effort:
            effort = defaults.get(model, "")
        name = _short_model(resolved.get(model) or model) if model else words["unknown"]
        level = effort or words["unknown"]
        row = rows.setdefault(name, {})
        row[level] = row.get(level, 0) + count
        if level not in levels:
            levels.append(level)
    # Effort columns only when some agent's effort is known; then an unknown one has its own column, last.
    known = [level for level in levels if level != words["unknown"]]
    columns = []
    if known:
        columns = [level for level in EFFORT_ORDER if level in known] + sorted([level for level in known if level not in EFFORT_ORDER])
        if words["unknown"] in levels:
            columns.append(words["unknown"])
    names = sorted(rows.keys(), key = lambda name: (-_sum(rows[name].values()), name))
    lines = [
        "| " + " | ".join([words["model"], words["agents"]] + columns) + " |",
        "|" + "|".join([":--", ":-:"] + [":-:" for _ in columns]) + "|",
    ]
    for name in names:
        counts = rows[name]
        cells = [_text(name), str(_sum(counts.values()))] + [str(counts[level]) if counts.get(level, 0) else "" for level in columns]
        lines.append("| " + " | ".join(cells) + " |")
    totals = [_sum([rows[name].get(level, 0) for name in names]) for level in columns]
    last = ["**" + words["total"] + "**", "==**" + str(total) + "**=="] + ["**" + str(n) + "**" if n else "" for n in totals]
    lines.append("| " + " | ".join(last) + " |")
    return "\n".join(lines)

def _agents(own, children, runs, harness = "claude", model = "m1", effort = "high", catalog = {}):
    return agents_table({
        "harness": harness, "model": model, "effort": effort, "catalog": catalog,
        "own": own, "children": children, "runs": runs,
    })

def test_agents_table():
    # v1.0.80 tests/sync/sync_test.cpp conversation_commands, its four tables and the idle line.
    if _agents(0, 0, []) != "No agents at work":
        fail("an idle AI has no agents at work")
    got = _agents(1, 6, [
        ["claude-opus-5-5", "high"], ["claude-opus-5-5", "medium"], ["claude-sonnet-5-5", "low"],
        ["", ""], ["grok-4", ""], ["claude-opus-5-5", "medium"],
    ])
    if got != ("| Model | Agents | low | medium | high | — |\n" +
               "|:--|:-:|:-:|:-:|:-:|:-:|\n" +
               "| Opus 5.5 | 3 |  | 2 | 1 |  |\n" +
               "| Sonnet 5.5 | 1 | 1 |  |  |  |\n" +
               "| grok-4 | 1 |  |  |  | 1 |\n" +
               "| m1 | 1 |  |  | 1 |  |\n" +
               "| — | 1 |  |  |  | 1 |\n" +
               "| **Total** | ==**7**== | **1** | **2** | **2** | **2** |"):
        fail(got)
    got = _agents(0, 2, [["grok-4", ""], ["grok-3", ""]])
    if got != "| Model | Agents |\n|:--|:-:|\n| grok-3 | 1 |\n| grok-4 | 1 |\n| **Total** | ==**2**== |":
        fail(got)

def test_a_name_and_the_id_it_stands_for_are_one_model():
    catalog = {"order": ["opus"], "models": {"opus": ["high"]}, "resolved": {"opus": "claude-opus-5-6"}}
    got = _agents(1, 2, [["claude-opus-5-6", "high"], ["opus", "high"]], model = "opus", catalog = catalog)
    if got != "| Model | Agents | high |\n|:--|:-:|:-:|\n| Opus 5.6 | 3 | 3 |\n| **Total** | ==**3**== | **3** |":
        fail(got)

def test_agents_with_nothing_chosen():
    levels = ["minimal", "low", "medium", "high", "xhigh", "max"]
    muse = {"order": ["muse-wonder-1.0", "muse-spark-1.3"], "models": {"muse-wonder-1.0": levels, "muse-spark-1.3": levels}}
    got = _agents(1, 10, [["muse-spark-1.3", "medium"]] * 10, "muse", "", "", muse)
    if got != ("| Model | Agents | medium | high |\n" +
               "|:--|:-:|:-:|:-:|\n" +
               "| muse-spark-1.3 | 10 | 10 |  |\n" +
               "| muse-wonder-1.0 | 1 |  | 1 |\n" +
               "| **Total** | ==**11**== | **10** | **1** |"):
        fail(got)
    gemini = {
        "order": ["gemini-4-neon", "gemini-4-carbon", "gemini-4-hydrogen"],
        "models": {"gemini-4-neon": levels, "gemini-4-carbon": levels, "gemini-4-hydrogen": levels},
        "default_efforts": {"gemini-4-neon": "high", "gemini-4-carbon": "high", "gemini-4-hydrogen": "high"},
    }
    got = _agents(1, 26, [["gemini-4-hydrogen", "high"]] * 24, "antigravity", "gemini", "", gemini)
    if got != ("| Model | Agents | high | — |\n" +
               "|:--|:-:|:-:|:-:|\n" +
               "| gemini-4-hydrogen | 24 | 24 |  |\n" +
               "| — | 2 |  | 2 |\n" +
               "| gemini-4-neon | 1 | 1 |  |\n" +
               "| **Total** | ==**27**== | **25** | **2** |"):
        fail(got)

def _info(**more):
    state = {
        "ai": "ada", "harness": "codex", "model": "", "effort": "", "account_email": "", "login": "",
        "catalog": {}, "identity": {"pronouns": "", "repository": "", "directories": []},
    }
    state.update(more)
    return session_info(state)

def test_session_info():
    got = _info()
    if got != ("**Session info**\n\n- **AI:** ada\n- **Harness:** codex\n- **Account:** email unavailable (unknown)\n" +
               "- **Model:** ` unreported `\n- **Effort:** harness default\n- **Repository:** unreported\n\n" +
               "**" + DIRECTORIES_TITLE + "**\n\nUnreported"):
        fail(got)
    catalog = {
        "order": ["fable", "opus"], "models": {"fable": ["low"], "opus": []},
        "contexts": {"fable": {"family": "fable", "context": "1m"}},
        "resolved": {"fable": "claude-fable-5-2"}, "default_efforts": {"fable": "low"},
    }
    got = _info(
        harness = "claude", account_email = "ada_b@example.com", login = "in", catalog = catalog,
        identity = {"pronouns": "she/her", "repository": "https://example.com/a (b)", "directories": ["/work/ada", "/w`x"]},
    )
    if got != ("**Session info**\n\n- **AI:** ada\n- **Pronouns:** she/her\n- **Harness:** claude\n" +
               "- **Account:** ada\\_b@example.com (signed in)\n- **Model:** ` fable (1M) ` → ` claude-fable-5-2 `\n" +
               "- **Effort:** low\n- **Repository:** [https://example.com/a (b)](https://example.com/a%20%28b%29)\n\n" +
               "**" + DIRECTORIES_TITLE + "**\n\n- ` /work/ada `\n- `` /w`x ``"):
        fail(got)
    if "` opus `\n- **Effort:** max" not in _info(model = "opus", effort = "max", catalog = catalog):
        fail("the session's own model and effort come first")
    if "- **Repository:** ` git@example.com:a/b `" not in _info(identity = {"pronouns": "", "repository": "git@example.com:a/b", "directories": []}):
        fail("a remote that is no page is code")

def test_update_answers():
    if update_answers(False, "") != [UPDATE_NONE] or update_answers(True, "") != [UPDATE_ASKED, UPDATE_DUE]:
        fail("what /update says")
    if update_answers(True, "disk full")[1] != "Could not schedule the global refresh: disk full":
        fail("a request that was not kept says why")
