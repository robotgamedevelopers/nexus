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
    if k == "busy-not-beside":
        return ("turns are running on " + g("harness") + " and " + g("program") + " is not reached through " +
                g("harness") + "'s own install directory (" + (g("dir") if g("dir") else "none") + "), so " +
                "nothing was installed under them; it is tried again at the next check")
    if k == "old-gone":
        return ("the update removed " + g("version") + ", which running turns use, and it could not be put back: " +
                g("detail"))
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
    # nexus's own copy of Codex (app/drivers/vendor_fetch.h; v1's nexus_rpc/harness_fetch.py, its words)
    if k == "no-fetch":
        return "nexus has no fetcher for " + g("harness") + " here, so nothing was installed"
    if k == "fetch-failed":
        what = g("harness") + (" " + g("version") if g("version") else "'s newest")
        return "nexus could not fetch " + what + ", so nothing was installed: " + inner
    if k == "fetch-placed-nothing":
        return "nexus's fetch of " + g("harness") + " named no file it placed; nothing was switched"
    if k == "places-not-file":
        return ("the last link of " + g("program") + " does not name its file, so the version fetched could not be " +
                "switched to; nothing was installed")
    if k == "switch-failed":
        return "the version fetched to " + g("placed") + " could not be switched to: " + g("detail")
    if k == "no-answer-after-fetch":
        return "after nexus switched it to the version fetched, " + g("program") + " answers no version: " + inner
    if k == "back-onto-tried":
        return ("the copy of " + g("version") + " would go back over " + g("path") + ", the file the version tried " +
                "runs from, so it was not put back")
    if k == "fetch-platform":
        return ("no vendor build is fetched for " + g("system") + " on " + g("machine") + ": nexus fetches for Linux " +
                "and macOS, on x86-64 and arm64 (on Windows, run nexus in WSL2)")
    if k == "fetch-no-target":
        return "Codex has no release for " + g("os") + " " + g("arch")
    if k == "fetch-not-codex":
        return "nexus fetches Codex here, not " + g("harness")
    if k == "fetch-not-version":
        return "'" + g("version") + "' is not a version"
    if k == "fetch-vendor-not-version":
        return "the vendor's version '" + g("version") + "' is not a version"
    if k == "fetch-directory":
        return g("directory") + " is not an absolute directory"
    if k == "fetch-not-https":
        return g("url") + " is not an HTTPS address"
    if k == "fetch-no-network":
        return "nexus has no way to the network here"
    if k == "fetch-too-large":
        return g("url") + " is larger than " + g("limit") + " bytes"
    if k == "fetch-not-json":
        return g("what") + " is not JSON"
    if k == "fetch-not-object":
        return g("what") + " is not a JSON object"
    if k == "fetch-no-release":
        return g("where") + " names no rust-v release"
    if k == "fetch-wrong-release":
        return g("where") + " is the release of " + g("found") + ", not " + g("version")
    if k == "fetch-no-asset":
        return "the Codex " + g("version") + " release has no one asset " + g("name")
    if k == "fetch-asset-elsewhere":
        return "the Codex " + g("version") + " release's " + g("name") + " is not at " + g("prefix")
    if k == "fetch-no-digest":
        return "the Codex " + g("version") + " release names no SHA-256 for " + g("name")
    if k == "fetch-digest":
        return (g("url") + ": its SHA256 is " + g("got") + ", and the vendor's is " + g("expected") +
                ": not kept")
    if k == "fetch-archive":
        return g("url") + " is not a gzip tar archive nexus reads: " + ARCHIVE_FAULTS.get(g("fault"), g("fault"))
    if k == "fetch-no-program":
        return g("url") + " does not hold one program named " + g("name")
    if k == "fetch-place":
        return g("path") + " could not be written: " + g("detail")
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
    if k == "will-go-back":
        return ("the step did not end (" + inner + "); it may have installed, so " + g("from") +
                " goes back at the next quiet moment, and starts run its copy or wait meanwhile")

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

# Why an archive was refused (app/drivers/inflate.h Fault).
ARCHIVE_FAULTS = {
    "truncated": "it ends before its data does",
    "header": "its gzip header is not one",
    "block": "a compressed block is malformed",
    "code": "a Huffman code in it is malformed",
    "symbol": "a compressed symbol in it is malformed",
    "distance": "a back reference in it points before its start",
    "too-large": "it inflates past the limit",
    "crc": "its CRC-32 does not match what it inflates to",
    "size": "its length does not match what it inflates to",
    "trailing": "bytes follow its last member",
    "tar": "its tar headers are not ones nexus reads",
}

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
        ("claude", {"kind": "newer", "installed": "2.1.289", "latest": "2.1.333", "harness": "claude", "beside": "yes"},
         "harness claude: checked: 2.1.333 is newer than 2.1.289; it is installed beside the version the AIs on " +
         "claude run, which their running turns keep"),
        ("antigravity", {"kind": "newer", "installed": "1.4.0", "latest": "1.5.0", "harness": "antigravity",
                         "beside": "no"},
         "harness antigravity: checked: 1.5.0 is newer than 1.4.0; it is installed when no AI on antigravity works"),
        ("claude", {"kind": "failed", "why": "busy-not-beside", "why.harness": "claude",
                    "why.program": "/usr/local/bin/claude", "why.dir": "/.local/share/claude/versions/"},
         "harness claude: the update failed, nothing changed: turns are running on claude and /usr/local/bin/claude " +
         "is not reached through claude's own install directory (/.local/share/claude/versions/), so nothing was " +
         "installed under them; it is tried again at the next check"),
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
        ("codex", {"kind": "back-failed", "harness": "codex", "from": "0.153.4", "to": "0.154.0", "why": "old-gone",
                   "why.version": "0.153.4", "why.detail": "no space", "back": "back-detail", "back.detail": "no space"},
         "harness codex: refused 0.154.0 but could not go back to 0.153.4: the update removed 0.153.4, which running " +
         "turns use, and it could not be put back: no space; going back failed: no space; update codex by hand " +
         "(`codex update`)"),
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
        ("claude", {"kind": "will-go-back", "from": "2.1.289", "why": "step-did-not-finish"},
         "harness claude: the step did not end (the step ended before it finished); it may have installed, so " +
         "2.1.289 goes back at the next quiet moment, and starts run its copy or wait meanwhile"),
        ("codex", {"kind": "check-failed", "why": "step-did-not-finish"},
         "harness codex: checked: the check failed: the step ended before it finished"),
        ("codex", {"kind": "look-failed", "why": "on-loop"},
         "harness codex: looked: its version could not be read: the step was asked to run on the server's loop, so " +
         "nothing ran"),
        ("muse", {"kind": "look-failed", "why": "printed-no-version", "why.program": "/h/bin/muse"},
         "harness muse: looked: its version could not be read: `/h/bin/muse --version` printed no version"),
        # nexus's own copy of Codex: v1's own words (drivers/rpc/nexus_rpc/harness_fetch.py, src/server/harness_update.cpp
        # on rowan/harness-update-busy-fleet), each under the update's failure.
        ("codex", {"kind": "failed", "why": "fetch-failed", "why.harness": "codex", "why.version": "0.154.0",
                   "why.why": "fetch-digest", "why.why.url": "https://github.com/openai/codex/releases/download/a.tgz",
                   "why.why.got": "ab", "why.why.expected": "cd"},
         "harness codex: the update failed, nothing changed: nexus could not fetch codex 0.154.0, so nothing was " +
         "installed: https://github.com/openai/codex/releases/download/a.tgz: its SHA256 is ab, and the vendor's is " +
         "cd: not kept"),
        ("codex", {"kind": "failed", "why": "fetch-failed", "why.harness": "codex", "why.why": "fetch-no-release",
                   "why.why.where": "https://api.github.com/repos/openai/codex/releases/latest"},
         "harness codex: the update failed, nothing changed: nexus could not fetch codex's newest, so nothing was " +
         "installed: https://api.github.com/repos/openai/codex/releases/latest names no rust-v release"),
        ("codex", {"kind": "failed", "why": "places-not-file", "why.program": "/srv/harness-binaries/codex"},
         "harness codex: the update failed, nothing changed: the last link of /srv/harness-binaries/codex does not " +
         "name its file, so the version fetched could not be switched to; nothing was installed"),
        ("codex", {"kind": "failed", "why": "switch-failed", "why.placed": "/srv/hb/codex-0.154.0-linux-x86_64/codex",
                   "why.detail": "read-only"},
         "harness codex: the update failed, nothing changed: the version fetched to " +
         "/srv/hb/codex-0.154.0-linux-x86_64/codex could not be switched to: read-only"),
        ("codex", {"kind": "failed", "why": "no-fetch", "why.harness": "codex"},
         "harness codex: the update failed, nothing changed: nexus has no fetcher for codex here, so nothing was " +
         "installed"),
        ("codex", {"kind": "failed", "why": "fetch-placed-nothing", "why.harness": "codex"},
         "harness codex: the update failed, nothing changed: nexus's fetch of codex named no file it placed; nothing " +
         "was switched"),
        ("codex", {"kind": "refused", "from": "0.153.4", "to": "(no version)", "why": "no-answer-after-fetch",
                   "why.program": "/srv/hb/codex", "why.why": "command", "why.why.command": "/srv/hb/codex --version",
                   "why.why.end": "exited", "why.why.code": "1"},
         "harness codex: refused (no version) and went back to 0.153.4: after nexus switched it to the version " +
         "fetched, /srv/hb/codex answers no version: `/srv/hb/codex --version` exited with status 1"),
        ("codex", {"kind": "back-failed", "harness": "codex", "from": "0.153.4", "to": "0.154.0",
                   "back": "back-onto-tried", "back.version": "0.153.4", "back.path": "/srv/hb/codex-0.154.0/codex"},
         "harness codex: refused 0.154.0 but could not go back to 0.153.4: the copy of 0.153.4 would go back over " +
         "/srv/hb/codex-0.154.0/codex, the file the version tried runs from, so it was not put back; update codex " +
         "by hand (`codex update`)"),
    ]
    fetches = [
        ({"kind": "fetch-platform", "system": "win32", "machine": "x86_64"},
         "no vendor build is fetched for win32 on x86_64: nexus fetches for Linux and macOS, on x86-64 and arm64 " +
         "(on Windows, run nexus in WSL2)"),
        ({"kind": "fetch-no-target", "os": "freebsd", "arch": "x86_64"}, "Codex has no release for freebsd x86_64"),
        ({"kind": "fetch-not-codex", "harness": "grok"}, "nexus fetches Codex here, not grok"),
        ({"kind": "fetch-not-version", "version": "../x"}, "'../x' is not a version"),
        ({"kind": "fetch-vendor-not-version", "version": "x/y"}, "the vendor's version 'x/y' is not a version"),
        ({"kind": "fetch-directory", "directory": "rel/dir"}, "rel/dir is not an absolute directory"),
        ({"kind": "fetch-not-https", "url": "http://x"}, "http://x is not an HTTPS address"),
        ({"kind": "fetch-no-network"}, "nexus has no way to the network here"),
        ({"kind": "fetch-too-large", "url": "https://x", "limit": "16777216"}, "https://x is larger than 16777216 bytes"),
        ({"kind": "fetch-not-json", "what": "https://x"}, "https://x is not JSON"),
        ({"kind": "fetch-not-object", "what": "https://x"}, "https://x is not a JSON object"),
        ({"kind": "fetch-wrong-release", "where": "https://x/tags/rust-v0.154.0", "found": "0.155.0",
          "version": "0.154.0"}, "https://x/tags/rust-v0.154.0 is the release of 0.155.0, not 0.154.0"),
        ({"kind": "fetch-no-asset", "version": "0.154.0", "name": "codex-aarch64-apple-darwin.tar.gz", "count": "2"},
         "the Codex 0.154.0 release has no one asset codex-aarch64-apple-darwin.tar.gz"),
        ({"kind": "fetch-asset-elsewhere", "version": "0.154.0", "name": "codex-a.tar.gz",
          "prefix": "https://github.com/openai/codex/releases/download/"},
         "the Codex 0.154.0 release's codex-a.tar.gz is not at https://github.com/openai/codex/releases/download/"),
        ({"kind": "fetch-no-digest", "version": "0.154.0", "name": "codex-a.tar.gz"},
         "the Codex 0.154.0 release names no SHA-256 for codex-a.tar.gz"),
        ({"kind": "fetch-archive", "url": "https://x", "fault": "crc"},
         "https://x is not a gzip tar archive nexus reads: its CRC-32 does not match what it inflates to"),
        ({"kind": "fetch-no-program", "url": "https://x", "name": "codex-a"},
         "https://x does not hold one program named codex-a"),
        ({"kind": "fetch-place", "path": "/srv/hb/codex-0.154.0-linux-x86_64/codex", "detail": "No space left on device"},
         "/srv/hb/codex-0.154.0-linux-x86_64/codex could not be written: No space left on device"),
    ]
    for note, want in fetches:
        if vendor_update_text(note) != want:
            fail("vendor_update_text(%s): %s" % (note["kind"], vendor_update_text(note)))
    for fault in ["truncated", "header", "block", "code", "symbol", "distance", "too-large", "crc", "size", "trailing",
                  "tar"]:
        if fault not in ARCHIVE_FAULTS:
            fail("every archive fault has words: " + fault)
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
