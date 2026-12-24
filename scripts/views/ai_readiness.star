"""Why an AI cannot run, and the one action that fixes it: v1.0.80's sentences (src/server/ai_health.cpp) from the
facts of an ai_info record (sync_facts("ai_info")). v1 said to run `nexus-server config reload` or edit the drivers file;
v2 reads ais.json and driver-launch.json when it opens, so the words say to restart nexus."""

__exports__ = ("ai_ready_reason", "ai_ready_fix")

_ERRORS = {
    "ENOENT": "No such file or directory",
    "ENOTDIR": "Not a directory",
    "EACCES": "Permission denied",
    "EPERM": "Operation not permitted",
    "EIO": "Input/output error",
}

_PLACES = {
    "other": " on another volume",
    "network": " on a network volume",
    "protected": " in a protected folder",
}

_RELOAD = " and restart nexus."

def _error(f):
    return _ERRORS.get(f["error"], "error " + f["error"])

def _missing(f):
    return f["error"] in ("ENOENT", "ENOTDIR")

def ai_ready_reason(f):
    """Why the AI is not ready, in one sentence; empty when nothing is known to stop it."""
    ai = f["ai"]
    check = f["check"]
    if f["readiness"] != "not_ready":
        return ""
    if check == "machine":
        return (ai + "'s instance is on the machine " + f["machine"] +
                ", and this nexus-server does not start a driver on another machine yet.")
    if check == "driver":
        if f["harness"] == "":
            return ai + " has no harness: it links no account."
        return ai + " runs " + f["harness"] + ", and driver-launch.json has no program for it."
    if check == "account":
        if f["harness"] == "":
            return ai + " has no account, and its driver needs one."
        return ai + " has no account, and its " + f["harness"] + " driver needs one."
    if check == "harness":
        return ai + "'s harness, " + f["harness"] + ", is not at " + f["path"] + " (" + _error(f) + ")."
    if check == "home_path":
        return ai + " has no directory to work in."
    if check == "cwd":
        which = ai + "'s directory " + f["path"]
        if _missing(f):
            return which + " does not exist."
        if f["place"] != "" or not f["opened"]:
            how = " (Operation not permitted)" if f["opened"] else (
                " (no grant yet: nexus did not open it, so macOS put up no prompt)")
            return ("macOS privacy does not let nexus-server read " + which + _PLACES.get(f["place"], "") + how +
                    ", so " + ai + " cannot start.")
        if f["error"] in ("EACCES", "EPERM"):
            return "nexus-server's user cannot read " + which + " (" + _error(f) + ")."
        return "nexus-server cannot read " + which + " (" + _error(f) + ")."
    if check == "network":
        return (ai + " can't reach its provider, so " + ai + "'s account " + f["account"] +
                " could not be checked; its login is kept.")
    if check == "sign_in":
        return ai + "'s account " + f["account"] + " is not signed in."
    return ai + " is not ready (" + check + ")."

def _privacy_fix(f):
    if f["place"] == "protected":
        grant = ("In System Settings > Privacy & Security > Files & Folders, turn on the folder for nexus" +
                 ", or add it under Full Disk Access")
    else:
        grant = "In System Settings > Privacy & Security > Full Disk Access, turn on nexus"
        if f["place"] == "other":
            grant += " (or under Files & Folders, its Removable Volumes)"
        if f["place"] == "network":
            grant += " (or under Files & Folders, its Network Volumes)"
    return (grant + "; the check runs again by itself within half a minute. Or move " + f["ai"] + "'s home to " +
            f["default_home"] + " on this Mac's own disk, which needs no grant.")

def ai_ready_fix(f):
    """The one action that makes the AI ready; empty when nothing is known to stop it."""
    ai = f["ai"]
    check = f["check"]
    if f["readiness"] != "not_ready":
        return ""
    if check == "machine":
        return ("Give " + ai + " an instance on this machine in ais.json (its first instance is the one a new session " +
                "takes)" + _RELOAD)
    if check == "driver":
        if f["harness"] == "":
            return ("Link an account to " + ai + " in ais.json (its \"accounts\" and \"default\"; the account's " +
                    "provider is the harness it runs)" + _RELOAD)
        return "Add " + f["harness"] + "'s program to driver-launch.json" + _RELOAD
    if check == "account":
        kind = "an" if f["harness"] == "" else "a " + f["harness"]
        return ("Link " + kind + " account to " + ai + " in ais.json (its \"accounts\" and \"default\")" +
                _RELOAD[:-1] + "; then sign it in from " + ai + "'s tab.")
    if check == "harness":
        return "Install " + f["harness"] + " there, or correct its program in driver-launch.json" + _RELOAD
    if check == "home_path":
        return "Give " + ai + " an instance in ais.json with \"dir\": \"" + f["default_home"] + "\"" + _RELOAD
    if check == "cwd":
        if _missing(f):
            return ("Create it (`mkdir -p " + f["path"] + "`), or point " + ai + " at a directory that exists, such as " +
                    f["default_home"] + " (ais.json, its instance's \"dir\"),") + _RELOAD
        if f["place"] != "" or not f["opened"]:
            return _privacy_fix(f)
        if f["error"] in ("EACCES", "EPERM"):
            return ("Let this user read it (`chmod u+rx " + f["path"] + "`), or point " + ai +
                    " at a directory of its own, such as " + f["default_home"] + ".")
        return ("Point " + ai + " at a directory on this machine's own disk, such as " + f["default_home"] +
                " (ais.json, its instance's \"dir\"),") + _RELOAD
    if check == "network":
        return "Nothing to do: nexus tries again by itself once the network is back."
    if check == "sign_in":
        return "Open " + ai + "'s tab and press Enter on the sign-in card."
    return ""

def _facts(check, **more):
    f = {
        "ai": "ada", "readiness": "not_ready", "check": check, "harness": "codex", "account": "work", "path": "",
        "error": "", "place": "", "opened": True, "machine": "", "default_home": "/home/pat/NexusWorkspaces/ada",
    }
    f.update(more)
    return f

def test_every_check_has_words():
    for check in ("machine", "driver", "account", "harness", "home_path", "cwd", "network", "sign_in"):
        f = _facts(check, path = "/w", error = "EIO", machine = "attic")
        reason = ai_ready_reason(f)
        if not reason.startswith("ada") and not reason.startswith("nexus-server cannot read ada's"):
            fail("no reason for " + check + ": " + reason)
        if "is not ready (" in reason or not reason.endswith("."):
            fail("no words of its own for " + check)
        if not ai_ready_fix(f).endswith("."):
            fail("no fix for " + check)

def test_reasons_are_v1s():
    if ai_ready_reason(_facts("sign_in")) != "ada's account work is not signed in.":
        fail("sign_in")
    if ai_ready_reason(_facts("harness", path = "/bin/x", error = "ENOENT")) != "ada's harness, codex, is not at /bin/x (No such file or directory).":
        fail("harness")
    if ai_ready_reason(_facts("cwd", path = "/w", error = "ENOENT")) != "ada's directory /w does not exist.":
        fail("a missing directory")
    unasked = _facts("cwd", path = "/Volumes/x/ada", error = "EPERM", place = "other", opened = False)
    if ai_ready_reason(unasked) != "macOS privacy does not let nexus-server read ada's directory /Volumes/x/ada on another volume (no grant yet: nexus did not open it, so macOS put up no prompt), so ada cannot start.":
        fail("a volume with no grant")
    if "its Removable Volumes" not in ai_ready_fix(unasked):
        fail("the grant to make")

def test_ready_says_nothing():
    for state in ("ready", "unknown", "checking"):
        f = _facts("unproven", readiness = state)
        if ai_ready_reason(f) != "" or ai_ready_fix(f) != "":
            fail("words for an AI that is " + state)
