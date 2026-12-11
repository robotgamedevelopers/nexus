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
    "/.ssh", "/.aws", "/.gnupg", "/.nexus", "/.config",
    "/library", "/music", "/documents", "/pictures", "/movies", "/desktop", "/downloads",
]

def _safe_root(path, home):
    if not path or type(path) != "string" or not path.startswith("/") or ":" in path:
        return False
    for seg in path.split("/"):
        if seg == "..":
            return False
    p = path.rstrip("/") if len(path) > 1 else path
    h = home.rstrip("/") if len(home) > 1 else home
    pl = p.lower()
    hl = h.lower()
    if pl in ["/", "/users", "/home", "/volumes", "/system", "/library", hl]:
        return False
    # Never allow an ancestor of home
    if hl and (hl == pl or hl.startswith(pl + "/")):
        return False
    for f in FORBIDDEN_ROOTS:
        if hl and (pl == hl + f or pl.startswith(hl + f + "/")):
            return False
    return True

def plan_housekeeping(context, config = {}):
    home = context.get("home", "/Users/glenn").rstrip("/")
    free_pct = context.get("free_percent", 100)
    free_gib = context.get("free_gib", 1000)
    keep_pins = list(context.get("keep_pins", [])) + list(config.get("keep", []))
    raw_roots = list(context.get("work_roots", [])) + list(config.get("roots", []))
    candidates = context.get("candidates", [])

    roots = []
    for r in raw_roots:
        if _safe_root(r, home) and r not in roots:
            roots.append(r)

    low_pct = config.get("low_free_percent", DEFAULTS["low_free_percent"])
    low_gib = config.get("low_free_gib", DEFAULTS["low_free_gib"])
    under_pressure = free_pct < low_pct or free_gib < low_gib

    prune = []
    preserved = []
    mdworker_ignore = [r + "/.metadata_never_index" for r in roots]

    for c in candidates:
        p = c.get("path", "")
        age_h = c.get("idle_hours", 0)
        kind = c.get("kind", "")
        pinned = False
        for k in keep_pins:
            if p == k or p.startswith(k + "/") or bool(c.get("has_nexus_keep", False)):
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

    # Traversal (..), /Volumes, /System, /Library, and case-insensitive personal/credential dirs never pruned or indexed
    adv_plan = plan_housekeeping({
        "home": "/Users/glenn",
        "free_percent": 5,
        "free_gib": 10,
        "work_roots": ["/Volumes", "/System", "/Library", "/Users/glenn/NexusWorkspaces/../.ssh", "/Users/glenn/.SSH", "/Users/glenn/DOCUMENTS"],
        "candidates": [
            {"path": "/Users/glenn/NexusWorkspaces/../.ssh/id_ed25519", "kind": "temp", "idle_hours": 100},
            {"path": "/Users/glenn/DESKTOP/notes", "kind": "temp", "idle_hours": 100},
            {"path": "/Users/glenn/.aws/credentials", "kind": "temp", "idle_hours": 100},
            {"path": "/Volumes/nova/scratch", "kind": "build", "idle_hours": 100},
        ],
    })
    if len(adv_plan["roots"]) != 0:
        fail("adversarial roots escaped housekeeping floor: " + str(adv_plan["roots"]))
    for bad_c in [
        "/Users/glenn/NexusWorkspaces/../.ssh/id_ed25519",
        "/Users/glenn/DESKTOP/notes",
        "/Users/glenn/.aws/credentials",
    ]:
        if bad_c in adv_plan["prune"]:
            fail("adversarial candidate must never be pruned: " + bad_c)
