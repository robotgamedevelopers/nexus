"""What a typed /model or /effort does, by the models the session's harness offers (v1.0.80 policy/rules/server/
conversation.star): alone, it names the choices; with one of them, it sets it, without a word; with anything else, it
says so and names the choices, and nothing changes.

`catalog` is the session's model_catalog fact (app/sync/picker_info.h). With none known yet the answer is None, and the
engine takes what was typed as it is."""

load("scripts/views/model_names.star", "catalog_labels")

def _code(value):
    longest = 0
    run = 0
    for char in value.elems():
        run = run + 1 if char == "`" else 0
        longest = max(longest, run)
    fence = "`" * (longest + 1)
    return fence + " " + value + " " + fence

def _parts(name):
    """An id's words, its family and version numbers among them: "claude-opus-5-6" and "gpt-5.3" alike."""
    parts = []
    word = ""
    for char in name.lower().elems():
        if char.isalnum():
            word += char
        elif word:
            parts.append(word)
            word = ""
    return parts + ([word] if word else [])

def _chosen(name, choices, resolved):
    """The choice `name` means: itself, the one standing for that full id, or the newest of a family."""
    if name in choices:
        return name
    for candidate in choices:
        if resolved.get(candidate) == name:
            return candidate
    best = None
    latest = []
    for candidate in choices:
        parts = _parts(resolved.get(candidate) or candidate)
        if name.lower() not in parts:
            continue
        version = [int(part) for part in parts if part.isdigit()]
        if best == None or version > latest:
            best = candidate
            latest = version
    return best

def _list(title, rows):
    return {"notice": "**" + title + "**\n\n" + "\n".join(["- " + row for row in rows])}

def setting_command(command, args, harness, model, effort, catalog):
    """`command` is "model" or "effort", `args` the words after it, `model` and `effort` the session's own ("" for the
    harness's default). {"notice": words}, or {"model", "effort"}: what to set, either or both. A model other than the
    session's own does not keep its effort, the harness's default chosen by its name neither (v1 hub.cpp, Hub::set)."""
    models = catalog.get("models", {}) if catalog else {}
    order = [m for m in catalog.get("order", []) if m in models] if catalog else []
    if not order:
        return None
    resolved = catalog.get("resolved", {})
    labels = catalog_labels(catalog)
    # One set before any catalog was known may be a full id: it is the choice standing for it.
    current = model or order[0]
    if current not in models:
        current = ([m for m in order if resolved.get(m) == current] + [current])[0]
    if command == "effort":
        choices = models.get(current, [])
        if not choices and current in models:
            return {"notice": current + " has no effort levels in " + harness + "; it runs at the model's own."}
        if not choices:
            return {"notice": "No effort choices reported by " + harness + "."}
        if not args:
            return _list("Effort levels", [_code(v) + (" **(current)**" if v == effort else "") for v in choices])
        if len(args) == 1 and args[0] in choices:
            return {"effort": args[0]}
        return {"notice": "Unknown effort level for " + current + " " + _code(" ".join(args)) + ". The choices: " +
                          ", ".join([_code(v) for v in choices]) + "."}
    if not args:
        rows = []
        for value in order:
            name = labels.get(value) or value
            target = resolved.get(value)
            rows.append(_code(name) + (" → " + _code(target) if target and target != name else "") +
                        (" **(current)**" if value == current else ""))
        return _list("Models", rows)
    chosen = _chosen(args[0], order, resolved)
    if chosen and len(args) == 1:
        return {"model": chosen} if chosen == model else {"model": chosen, "effort": ""}
    if chosen and len(args) == 2:
        efforts = models[chosen]
        if not efforts:
            return {"notice": chosen + " has no effort levels in " + harness + "; use /model " + chosen + " on its own."}
        if args[1] not in efforts:
            return {"notice": "Available effort levels for " + chosen + ": " + ", ".join(efforts) + "."}
        return {"model": chosen, "effort": args[1]}
    return {"notice": "Unknown model " + _code(" ".join(args)) + ". The choices: " + ", ".join([_code(v) for v in order]) + "."}

_CATALOG = {
    "order": ["opus", "fable", "old"],
    "models": {"opus": ["low", "medium"], "fable": [], "old": ["low"]},
    "resolved": {"opus": "claude-opus-5-6", "fable": "claude-fable-5-2", "old": "claude-opus-4-1"},
    "contexts": {"fable": {"family": "fable", "context": "1m"}},
}

def _say(command, args, model = "", effort = ""):
    return setting_command(command, args, "claude", model, effort, _CATALOG)

def test_setting_command():
    for command, args, model, want in [
        ("model", ["fable"], "", {"model": "fable", "effort": ""}),
        ("model", ["fable"], "fable", {"model": "fable"}),
        ("model", ["claude-fable-5-2"], "", {"model": "fable", "effort": ""}),
        ("effort", ["low"], "claude-opus-4-1", {"effort": "low"}),
        ("model", ["Opus"], "", {"model": "opus", "effort": ""}),
        ("model", ["Opus"], "opus", {"model": "opus"}),
        ("model", ["opus", "low"], "", {"model": "opus", "effort": "low"}),
        ("model", ["opus", "high"], "", {"notice": "Available effort levels for opus: low, medium."}),
        ("model", ["fable", "low"], "", {"notice": "fable has no effort levels in claude; use /model fable on its own."}),
        ("model", ["banana"], "", {"notice": "Unknown model ` banana `. The choices: ` opus `, ` fable `, ` old `."}),
        ("effort", ["medium"], "", {"effort": "medium"}),
        ("effort", ["high"], "", {"notice": "Unknown effort level for opus ` high `. The choices: ` low `, ` medium `."}),
        ("effort", [], "fable", {"notice": "fable has no effort levels in claude; it runs at the model's own."}),
        ("effort", ["low"], "gone", {"notice": "No effort choices reported by claude."}),
    ]:
        got = _say(command, args, model)
        if got != want:
            fail("%s %s: %s" % (command, args, got))
    if _say("model", [], "fable")["notice"] != ("**Models**\n\n- ` opus ` → ` claude-opus-5-6 `\n" +
                                                 "- ` fable (1M) ` → ` claude-fable-5-2 ` **(current)**\n- ` old ` → ` claude-opus-4-1 `"):
        fail(_say("model", [], "fable")["notice"])
    if _say("effort", [], "", "medium")["notice"] != "**Effort levels**\n\n- ` low `\n- ` medium ` **(current)**":
        fail(_say("effort", [], "", "medium")["notice"])
    for unknown in [None, {}, {"order": [], "models": {}}]:
        if setting_command("effort", ["high"], "codex", "", "", unknown) != None:
            fail("judged with no catalog")
