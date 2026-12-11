"""Game Layer S2: housekeeping retention windows, disk pressure, mdworker exclusions, and .nexus-keep pins."""

DEFAULTS = {
    "every_hours": 6,
    "pressure_check_minutes": 5,
    "low_free_percent": 10,
    "low_free_gib": 50,
    "quiet_hours": 24,
    "clone_quiet_days": 7,
    "cache_max_gib": 20,
    "job_keep_hours": 24,
}

FORBIDDEN_ROOTS = [
    "/.ssh", "/.aws", "/.gnupg", "/.kube", "/.docker", "/.nexus", "/.config", "/.trash",
    "/library", "/music", "/documents", "/pictures", "/movies", "/desktop", "/downloads",
    "/public", "/applications",
]

def _normalize_abs(path):
    if not path or type(path) != "string" or not path.startswith("/") or ":" in path or "\\" in path:
        return ""
    p = path.rstrip("/") if len(path) > 1 else path
    if not p:
        return ""
    if p == "/":
        return "/"
    for seg in p.split("/")[1:]:
        if seg == "" or seg == "." or seg == "..":
            return ""
    return p

def _safe_root(path, home):
    p = _normalize_abs(path)
    if not p:
        return False
    pl = p.lower()
    if pl in ["/", "/users", "/home", "/volumes"]:
        return False
    if pl == "/system" or pl.startswith("/system/") or pl == "/library" or pl.startswith("/library/"):
        return False
    h = _normalize_abs(home)
    hl = h.lower() if h else ""
    if hl:
        if pl == hl or hl.startswith(pl + "/"):
            return False
        for f in FORBIDDEN_ROOTS:
            if pl == hl + f or pl.startswith(hl + f + "/"):
                return False
    return True

def plan_housekeeping(context, config = {}):
    home_raw = context.get("home", "/Users/glenn")
    home = _normalize_abs(home_raw) or (home_raw.rstrip("/") if type(home_raw) == "string" else "")
    free_pct = context.get("free_percent", 100)
    free_gib = context.get("free_gib", 1000)
    keep_pins = list(context.get("keep_pins", [])) + list(config.get("keep", []))
    raw_roots = list(context.get("work_roots", [])) + list(config.get("roots", []))
    candidates = context.get("candidates", [])

    roots = []
    for r in raw_roots:
        if _safe_root(r, home):
            rn = _normalize_abs(r)
            if rn not in roots:
                roots.append(rn)

    norm_pins = []
    for k in keep_pins:
        kn = _normalize_abs(k)
        if kn:
            norm_pins.append(kn)

    low_pct = config.get("low_free_percent", DEFAULTS["low_free_percent"])
    low_gib = config.get("low_free_gib", DEFAULTS["low_free_gib"])
    under_pressure = free_pct < low_pct or free_gib < low_gib

    prune = []
    preserved = []
    mdworker_ignore = [r + "/.metadata_never_index" for r in roots]

    for c in candidates:
        p = c.get("path", "")
        pn = _normalize_abs(p)
        age_h = c.get("idle_hours", 0)
        kind = c.get("kind", "")
        pinned = bool(c.get("has_nexus_keep", False))
        if not pinned and pn:
            for k in norm_pins:
                if pn == k or pn.startswith(k + "/"):
                    pinned = True
                    break
        if pinned or not _safe_root(p, home):
            preserved.append(p)
        elif (kind in ["build", "spill", "temp", "tlc"] and (age_h >= DEFAULTS["quiet_hours"] or under_pressure)):
            prune.append(p)
        else:
            preserved.append(p)

    return {
        "roots": roots,
        "under_pressure": under_pressure,
        "prune": prune,
        "preserved": preserved,
        "mdworker_markers": mdworker_ignore,
    }

def test_housekeeping_policy():
    plan = plan_housekeeping({
        "home": "/Users/glenn",
        "free_percent": 8,
        "free_gib": 80,
        "keep_pins": ["/Users/glenn/NexusWorkspaces/emma/cairns"],
        "work_roots": ["/Users/glenn/NexusWorkspaces/emma", "/Users/glenn/.ssh", "/"],
        "candidates": [
            {"path": "/Users/glenn/NexusWorkspaces/emma/build", "kind": "build", "idle_hours": 1},
            {"path": "/Users/glenn/NexusWorkspaces/emma/cairns/s1", "kind": "spill", "idle_hours": 100},
            {"path": "/Users/glenn/NexusWorkspaces/emma/scratch/pinned", "kind": "temp", "idle_hours": 100, "has_nexus_keep": True},
        ],
    })
    if not plan["under_pressure"]:
        fail("8% free should trigger pressure")
    if "/Users/glenn/.ssh" in plan["roots"] or "/" in plan["roots"]:
        fail("forbidden root escaped housekeeping floor")
    if "/Users/glenn/NexusWorkspaces/emma/build" not in plan["prune"]:
        fail("build dir under disk pressure should prune")
    if "/Users/glenn/NexusWorkspaces/emma/cairns/s1" in plan["prune"] or "/Users/glenn/NexusWorkspaces/emma/scratch/pinned" in plan["prune"]:
        fail("pinned/nexus-keep paths must never be pruned")
    if "/Users/glenn/NexusWorkspaces/emma/.metadata_never_index" not in plan["mdworker_markers"]:
        fail("mdworker marker missing")

    # has_nexus_keep must still protect even when keep_pins is empty!
    nopin_plan = plan_housekeeping({
        "home": "/Users/glenn",
        "free_percent": 5,
        "free_gib": 10,
        "work_roots": ["/Users/glenn/NexusWorkspaces/emma"],
        "candidates": [
            {"path": "/Users/glenn/NexusWorkspaces/emma/scratch/keep_me", "kind": "temp", "idle_hours": 100, "has_nexus_keep": True},
        ],
    })
    if "/Users/glenn/NexusWorkspaces/emma/scratch/keep_me" in nopin_plan["prune"]:
        fail("has_nexus_keep must never be pruned even when keep_pins is empty")

    # Traversal (.., ., //, \), /Volumes, /System/*, /Library/*, and case-insensitive personal/credential dirs never pruned or indexed
    adv_plan = plan_housekeeping({
        "home": "/Users/glenn/",
        "free_percent": 5,
        "free_gib": 10,
        "work_roots": [
            "/Volumes", "/System", "/System/Library", "/Library", "/Library/Keychains",
            "/Users/glenn/NexusWorkspaces/../.ssh", "/Users/glenn/./.ssh", "/Users/glenn//.ssh",
            "//Library", "/Users/glenn/.SSH", "/Users/glenn/DOCUMENTS", "/Users/glenn/.KUBE",
        ],
        "candidates": [
            {"path": "/Users/glenn/NexusWorkspaces/../.ssh/id_ed25519", "kind": "temp", "idle_hours": 100},
            {"path": "/Users/glenn/./.ssh/id_ed25519", "kind": "temp", "idle_hours": 100},
            {"path": "/Users/glenn//.ssh/id_ed25519", "kind": "temp", "idle_hours": 100},
            {"path": "/Users/glenn/DESKTOP/notes", "kind": "temp", "idle_hours": 100},
            {"path": "/Users/glenn/.aws/credentials", "kind": "temp", "idle_hours": 100},
            {"path": "/Users/glenn/.kube/config", "kind": "temp", "idle_hours": 100},
            {"path": "/Library/Application Support/Nexus", "kind": "build", "idle_hours": 100},
            {"path": "/System/Volumes/Data/tmp", "kind": "temp", "idle_hours": 100},
            {"path": "//", "kind": "temp", "idle_hours": 100},
            {"path": "/Volumes/nova/scratch", "kind": "build", "idle_hours": 100},
        ],
    })
    if len(adv_plan["roots"]) != 0:
        fail("adversarial roots escaped housekeeping floor: " + str(adv_plan["roots"]))
    for bad_c in [
        "/Users/glenn/NexusWorkspaces/../.ssh/id_ed25519",
        "/Users/glenn/./.ssh/id_ed25519",
        "/Users/glenn//.ssh/id_ed25519",
        "/Users/glenn/DESKTOP/notes",
        "/Users/glenn/.aws/credentials",
        "/Users/glenn/.kube/config",
        "/Library/Application Support/Nexus",
        "/System/Volumes/Data/tmp",
        "//",
    ]:
        if bad_c in adv_plan["prune"]:
            fail("adversarial candidate must never be pruned: " + bad_c)
    if "/Volumes/nova/scratch" not in adv_plan["prune"]:
        fail("external volume workspace build dir should remain eligible")
