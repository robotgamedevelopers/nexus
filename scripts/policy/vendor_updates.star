"""Keeping each vendor's command-line program up to date: the policy, and every word the person reads of it.

The policy is v1.0.80's server rule `harness_updates` (policy/rules/server.star on main): how often each harness an AI
uses is checked for a newer version (0: never on a timer; a start refused for a version too old still checks once),
and the harnesses pinned to the version they have, never updated.

The words are v1.0.80's (src/server/harness_update.cpp on main): the server log's line for each check and update, and
`harnesses`' state and how to update by hand. app/drivers/vendor_update.h answers with notes, a kind and its fields
(a dict here: "kind" and each field by name); a reason inside a note is kept under "why" (its kind) and "why.<field>",
and a reason inside that under "why.why", and so on.
"""

def harness_updates(config = {}):
    updates = config.get("harness_updates", {})
    return {"every_seconds": updates.get("every_seconds", 86400), "pins": updates.get("pins", {})}

MANUAL = {
    "claude": "`claude update`",
    "codex": "`codex update`",
    "grok": "`grok update`",
    "antigravity": "`agy update`",
    "muse": "no update command is known for Muse: update it the way it was installed; `nexus-server harnesses` then " +
            "shows the new version",
}

def vendor_update_manual(harness):
    return MANUAL.get(harness, "its own updater")

def _sub(note, prefix):
    """The note kept under prefix ("why"), as a note of its own; None when there is none."""
    kind = note.get(prefix)
    if kind == None:
        return None
    out = {"kind": kind}
    start = prefix + "."
    for key in note:
        if key.startswith(start):
            out[key[len(start):]] = note[key]
    return out

def _at(f):
    v = f.get("installed", "")
    return v if v else "its version could not be read"

def _one(f, inner, back):
    """One note's words, with inner the words of the reason inside it and back those of the way back ("" for none)."""
    k = f["kind"]
    g = lambda name: f.get(name, "")

    # reasons
    if k == "command":
        end = g("end")
        if end == "exited":
            what = "exited with status " + g("code")
        elif end == "signaled":
            what = "was ended by signal " + g("code")
        elif end == "not-found":
            what = "was not found"
        elif end == "not-started":
            what = "could not be started"
        else:
            what = "did not finish within " + g("seconds") + " s"
        return "`" + g("command") + "` " + what + (": " + g("said") if g("said") else "")
    if k == "none-ready":
        if not g("ai"):
            return "no AI on " + g("harness") + " was reported before the update, so nothing was installed"
        return ("no AI on " + g("harness") + " was ready before the update, so nothing was installed: " + g("ai") +
                ": " + g("reason"))
    if k == "foreign-install":
        return (g("program") + " is not an install " + g("harness") + "'s own updater can update, so nothing was run; " +
                "update it the way it was installed")
    if k == "book-unreadable":
        return ("the book of vendor updates does not read" + (": " + inner if inner else "") +
                "; no harness is updated until it does")
    if k == "book-not-saved":
        return "the book of vendor updates could not be saved" + (": " + inner if inner else "")
    if k == "job-not-submitted":
        return "the step could not be started" + (": " + inner if inner else "")
    if k == "step-did-not-finish":
        return "the step ended before it finished"
    if k == "on-loop":
        return "the step was asked to run on the server's loop, so nothing ran"
    if k == "no-jobs":
        return "the server runs no jobs"
    if k == "job-refused":
        return "the server refused the job: " + g("detail")
    if k == "no-store":
        return "the server has no store"
    if k == "store-refused":
        return "the store refused it: " + g("detail")
    if k == "start-held-updating":
        return "a start on " + g("harness") + " waits while it is updated in place"
    if k == "start-held-going-back":
        return "a start on " + g("harness") + " waits while it goes back to " + g("from")
    if k == "printed-no-version":
        return "`" + g("program") + " --version` printed no version"
    if k == "check-printed-no-version":
        return "the check printed no version"
    if k == "canary-before":
        return "the AIs on " + g("harness") + " could not be checked before the update: " + inner
    if k == "detail":
        return g("text")
    if k == "no-keep":
        return "no copy of " + g("version") + " could be kept to go back to, so nothing was installed: " + g("detail")
    if k == "no-answer-after":
        return "after `" + g("command") + "`, " + g("program") + " answers no version: " + inner
    if k == "refused-before":
        return g("version") + " was refused before"
    if k == "past-ceiling":
        return g("version") + " is past " + g("ceiling") + ", the newest " + g("harness") + "'s driver works with"
    if k == "canary-after":
        return "the AIs on " + g("harness") + " could not be checked on " + g("version") + ": " + inner
    if k == "not-ready-after":
        reason = "its check did not report it" if g("missing") else g("reason")
        return g("ai") + " was ready on " + g("from") + " and is not on " + g("to") + ": " + reason
    if k == "back-detail":
        return "going back failed: " + g("detail")
    if k == "back-unreadable":
        return "after going back " + g("program") + " is unreadable: " + inner
    if k == "back-is":
        return "after going back " + g("program") + " is " + g("version")
    if k == "no-copy":
        return "no copy of " + (g("version") if g("version") else "the version before") + " was kept"
    if k == "back-not":
        return "after going back the version is not " + g("version")
    if k == "book-header":
        return "its first line is not `" + g("header") + "`"
    if k == "book-orphan-line":
        return "a line before the first harness: " + g("line")
    if k == "book-unended":
        return "it ends before its `end` line"

    # what a look or a check said
    if k == "looked":
        return "version " + g("version") if g("version") else "its version could not be read"
    if k == "look-failed":
        return "its version could not be read: " + inner
    if k == "check-failed":
        return "the check failed: " + inner
    if k == "newer":
        if g("beside") == "yes":
            return (g("latest") + " is newer than " + _at(f) + "; it is installed beside the version the AIs on " +
                    g("harness") + " run, which their running turns keep")
        return (g("latest") + " is newer than " + _at(f) + "; it is installed when no AI on " + g("harness") +
                " works")
    if k == "stays-refused":
        return "the newest, " + g("latest") + ", was refused before; staying on " + _at(f)
    if k == "stays-under-ceiling":
        return ("the newest, " + g("latest") + ", is past " + g("ceiling") + ", the newest its driver works with; " +
                "staying on " + _at(f))
    if k == "up-to-date":
        return "up to date at " + _at(f) + (" (the newest is " + g("latest") + ")" if g("latest") else "")

    # how an update ended
    if k == "same":
        return "nothing newer was installed; staying on " + g("from")
    if k == "recovered-same":
        return "after a stop in the middle of an update, " + g("from") + " was installed as before"
    if k == "updated":
        return "updated from " + g("from") + " to " + g("to")
    if k == "recovered-back":
        return "after a stop in the middle of an update, went back from " + g("to") + " to " + g("from")
    if k == "refused":
        return "refused " + g("to") + " and went back to " + g("from") + ": " + inner
    if k == "back-failed":
        parts = [p for p in [inner, back] if p]
        return ("refused " + g("to") + " but could not go back to " + g("from") + ": " + "; ".join(parts) +
                "; update " + g("harness") + " by hand (" + vendor_update_manual(g("harness")) + ")")
    if k == "failed":
        return "the update failed, nothing changed: " + inner

    # what a harness is doing (the state column of `harnesses`)
    if k == "pinned":
        return "pinned to " + g("version") + " by the policy; never updated"
    if k == "by-hand":
        return "reports its version; update by hand"
    if k == "held":
        return "held on " + g("version") + " after a refusal; update by hand"
    if k == "off":
        return "automatic updates off in the policy"
    if k == "foreign":
        return ("on " + g("version") + ", at " + g("program") + ", which its own updater cannot update; reports its " +
                "version; update it the way it was installed")
    if k == "stranded":
        said = ("stopped in the middle of an update from " + g("from") + " on " + g("book_program") +
                "; nothing goes back and no start is pinned to its copy")
        if g("program"):
            return ("harness " + g("harness") + " " + said + ", for its sessions now run " + g("program") +
                    ": check " + g("harness") + " by hand (" + vendor_update_manual(g("harness")) + ")")
        return said + "; check it by hand"
    if k == "going-back":
        return "going back to " + g("from") + " after a stop in the middle of an update"
    if k == "phase":
        return g("phase") + (" to install " + g("target") if g("target") else "")
    fail("vendor_updates.star: no words for the note kind " + k)

def _chain(note):
    """The note and the reasons inside it, outermost first (each takes a field, so there are fewer than its fields)."""
    chain = [note]
    for _ in range(len(note) + 1):
        inner = _sub(chain[-1], "why")
        if inner == None:
            break
        chain.append(inner)
    return chain

def _plain(note):
    """A note's words with its reasons said in place, innermost first (Starlark has no recursion)."""
    if note == None or not note.get("kind", ""):
        return ""
    said = ""
    for n in reversed(_chain(note)):
        said = _one(n, said, "")
    return said

def vendor_update_text(note):
    """A note's words, its reasons said in place, and, for a way back that failed, why it failed."""
    if note == None or not note.get("kind", ""):
        return ""
    said = ""
    for n in reversed(_chain(note)):
        said = _one(n, said, _plain(_sub(n, "back")) if n["kind"] == "back-failed" else "")
    return said

LOOKS = ["looked", "look-failed"]
CHECKS = ["check-failed", "newer", "stays-refused", "stays-under-ceiling", "up-to-date"]

def vendor_update_line(harness, note):
    """The server log's line for a check's, a look's or an update's end."""
    k = note.get("kind", "")
    head = "looked: " if k in LOOKS else ("checked: " if k in CHECKS else "")
    return "harness " + harness + ": " + head + vendor_update_text(note)

def test_vendor_updates_policy():
    if harness_updates({}) != {"every_seconds": 86400, "pins": {}}:
        fail("the default is a check a day and no pins")
    got = harness_updates({"harness_updates": {"every_seconds": 0, "pins": {"grok": "1.0.92"}}})
    if got["every_seconds"] != 0 or got["pins"] != {"grok": "1.0.92"}:
        fail("the config's interval and pins are the policy's")

    cases = [
        # v1.0.80's own lines (tests/server/harness_update_test.cpp on main).
        ("claude", {"kind": "looked", "version": "2.1.289"}, "harness claude: looked: version 2.1.289"),
        ("claude", {"kind": "up-to-date", "installed": "2.1.333", "latest": "2.1.333"},
         "harness claude: checked: up to date at 2.1.333 (the newest is 2.1.333)"),
        ("claude", {"kind": "newer", "installed": "2.1.289", "latest": "2.1.333", "harness": "claude"},
         "harness claude: checked: 2.1.333 is newer than 2.1.289; it is installed when no AI on claude works"),
        ("claude", {"kind": "updated", "from": "2.1.289", "to": "2.1.333"},
         "harness claude: updated from 2.1.289 to 2.1.333"),
        ("claude", {"kind": "refused", "from": "2.1.289", "to": "2.1.333", "why": "not-ready-after", "why.ai": "ai1",
                    "why.from": "2.1.289", "why.to": "2.1.333", "why.reason": "its tools step failed"},
         "harness claude: refused 2.1.333 and went back to 2.1.289: ai1 was ready on 2.1.289 and is not on 2.1.333: " +
         "its tools step failed"),
        ("claude", {"kind": "stays-refused", "installed": "2.1.289", "latest": "2.1.333"},
         "harness claude: checked: the newest, 2.1.333, was refused before; staying on 2.1.289"),
        ("claude", {"kind": "stays-under-ceiling", "installed": "2.1.289", "latest": "2.1.333", "ceiling": "2.1.330"},
         "harness claude: checked: the newest, 2.1.333, is past 2.1.330, the newest its driver works with; staying " +
         "on 2.1.289"),
        ("claude", {"kind": "check-failed", "why": "command", "why.command": "/usr/bin/curl -fsS", "why.end": "exited",
                    "why.code": "6", "why.said": "could not resolve host"},
         "harness claude: checked: the check failed: `/usr/bin/curl -fsS` exited with status 6: could not resolve host"),
        ("claude", {"kind": "back-failed", "harness": "claude", "from": "2.1.289", "to": "2.1.333",
                    "why": "not-ready-after", "why.ai": "ai1", "why.from": "2.1.289", "why.to": "2.1.333",
                    "why.reason": "it broke", "back": "back-detail", "back.detail": "read-only"},
         "harness claude: refused 2.1.333 but could not go back to 2.1.289: ai1 was ready on 2.1.289 and is not on " +
         "2.1.333: it broke; going back failed: read-only; update claude by hand (`claude update`)"),
        ("claude", {"kind": "refused", "from": "2.1.289", "to": "(no version)", "why": "no-answer-after",
                    "why.command": "/h/bin/claude", "why.program": "/h/bin/claude", "why.why": "command",
                    "why.why.command": "/h/bin/claude --version", "why.why.end": "not-found"},
         "harness claude: refused (no version) and went back to 2.1.289: after `/h/bin/claude`, /h/bin/claude " +
         "answers no version: `/h/bin/claude --version` was not found"),
        ("grok", {"kind": "recovered-back", "from": "1.0.92", "to": "1.0.93"},
         "harness grok: after a stop in the middle of an update, went back from 1.0.93 to 1.0.92"),
        ("grok", {"kind": "back-failed", "harness": "grok", "from": "1.0.92", "to": "1.0.93", "back": "no-copy",
                  "back.version": "1.0.92"},
         "harness grok: refused 1.0.93 but could not go back to 1.0.92: no copy of 1.0.92 was kept; update grok by " +
         "hand (`grok update`)"),
        ("grok", {"kind": "same", "from": "1.0.92"}, "harness grok: nothing newer was installed; staying on 1.0.92"),
        ("grok", {"kind": "failed", "why": "command", "why.command": "/h/bin/grok update", "why.end": "timed-out",
                  "why.seconds": "600"},
         "harness grok: the update failed, nothing changed: `/h/bin/grok update` did not finish within 600 s"),
        ("claude", {"kind": "failed", "why": "none-ready", "why.harness": "claude", "why.ai": "ai1",
                    "why.reason": "not signed in"},
         "harness claude: the update failed, nothing changed: no AI on claude was ready before the update, so " +
         "nothing was installed: ai1: not signed in"),
        ("codex", {"kind": "failed", "why": "foreign-install", "why.harness": "codex",
                   "why.program": "/srv/harness-binaries/codex"},
         "harness codex: the update failed, nothing changed: /srv/harness-binaries/codex is not an install codex's own " +
         "updater can update, so nothing was run; update it the way it was installed"),
        ("claude", {"kind": "failed", "why": "book-not-saved", "why.why": "store-refused",
                    "why.why.detail": "disk full"},
         "harness claude: the update failed, nothing changed: the book of vendor updates could not be saved: the " +
         "store refused it: disk full"),
        ("grok", {"kind": "failed", "why": "job-not-submitted", "why.why": "job-refused", "why.why.detail": "closed"},
         "harness grok: the update failed, nothing changed: the step could not be started: the server refused the " +
         "job: closed"),
        ("claude", {"kind": "newer", "harness": "claude", "installed": "2.1.289", "latest": "2.1.355",
                    "beside": "yes"},
         "harness claude: checked: 2.1.355 is newer than 2.1.289; it is installed beside the version the AIs on " +
         "claude run, which their running turns keep"),
        ("codex", {"kind": "check-failed", "why": "step-did-not-finish"},
         "harness codex: checked: the check failed: the step ended before it finished"),
        ("codex", {"kind": "look-failed", "why": "on-loop"},
         "harness codex: looked: its version could not be read: the step was asked to run on the server's loop, so " +
         "nothing ran"),
        ("muse", {"kind": "look-failed", "why": "printed-no-version", "why.program": "/h/bin/muse"},
         "harness muse: looked: its version could not be read: `/h/bin/muse --version` printed no version"),
    ]
    for harness, note, want in cases:
        said = vendor_update_line(harness, note)
        if said != want:
            fail("vendor_update_line(%s): %s, not %s" % (note["kind"], said, want))

    states = [
        ({"kind": "pinned", "version": "2.1.333"}, "pinned to 2.1.333 by the policy; never updated"),
        ({"kind": "by-hand"}, "reports its version; update by hand"),
        ({"kind": "held", "version": "1.0.92"}, "held on 1.0.92 after a refusal; update by hand"),
        ({"kind": "off"}, "automatic updates off in the policy"),
        ({"kind": "going-back", "from": "1.0.92"}, "going back to 1.0.92 after a stop in the middle of an update"),
        ({"kind": "phase", "phase": "waiting", "target": "2.1.333"}, "waiting to install 2.1.333"),
        ({"kind": "phase", "phase": "idle"}, "idle"),
        ({"kind": "book-unreadable", "why": "no-store"},
         "the book of vendor updates does not read: the server has no store; no harness is updated until it does"),
        ({"kind": "book-unreadable"}, "the book of vendor updates does not read; no harness is updated until it does"),
        ({"kind": "no-jobs"}, "the server runs no jobs"),
        ({"kind": "start-held-updating", "harness": "antigravity"},
         "a start on antigravity waits while it is updated in place"),
        ({"kind": "start-held-going-back", "harness": "claude", "from": "2.1.289"},
         "a start on claude waits while it goes back to 2.1.289"),
        ({"kind": "foreign", "harness": "codex", "version": "0.153.4", "program": "/srv/harness-binaries/codex"},
         "on 0.153.4, at /srv/harness-binaries/codex, which its own updater cannot update; reports its version; " +
         "update it the way it was installed"),
        ({"kind": "stranded", "harness": "codex", "from": "0.153.4", "book_program": "/h/a/codex"},
         "stopped in the middle of an update from 0.153.4 on /h/a/codex; nothing goes back and no start is pinned " +
         "to its copy; check it by hand"),
    ]
    stranded = {"kind": "stranded", "harness": "codex", "from": "0.153.4", "book_program": "/h/a/codex",
                "program": "/h/b/codex"}
    want = ("harness codex stopped in the middle of an update from 0.153.4 on /h/a/codex; nothing goes back and no " +
            "start is pinned to its copy, for its sessions now run /h/b/codex: check codex by hand (`codex update`)")
    if vendor_update_text(stranded) != want:
        fail("stranded: " + vendor_update_text(stranded))
    for note, want in states:
        if vendor_update_text(note) != want:
            fail("vendor_update_text(%s): %s" % (note["kind"], vendor_update_text(note)))
    for harness in ["claude", "codex", "grok", "antigravity", "muse"]:
        if not vendor_update_manual(harness):
            fail("every harness has a line for updating it by hand: " + harness)
