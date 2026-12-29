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

# policy/wall_floor_gen.py writes the next line from policy/wall_floor.txt: do not edit it.
NEXUS_DIRS = ["/.nexus", "/.nexus-v2", "/.nexus-vault-wrap", "/.nexus-v2-vault-wrap"]

FORBIDDEN_ROOTS = NEXUS_DIRS + ["/.ssh", "/.config", "/Library", "/Music", "/Documents", "/Pictures"]

def _safe_root(path, home):
    if not path or not path.startswith("/") or ":" in path:
        return False
    if path in ["/", "/Users", "/home", home]:
        return False
    for f in FORBIDDEN_ROOTS:
        if path == home + f or path.startswith(home + f + "/"):
            return False
    return True

def plan_housekeeping(context, config = {}):
    home = context["home"].rstrip("/")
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
        "home": "/Users/person",
        "free_percent": 8,
        "free_gib": 80,
        "keep_pins": ["/Users/person/NexusWorkspaces/emma/cairns"],
        "work_roots": ["/Users/person/NexusWorkspaces/emma", "/Users/person/.ssh", "/"],
        "candidates": [
            {"path": "/Users/person/NexusWorkspaces/emma/build", "kind": "build", "idle_hours": 1},
            {"path": "/Users/person/NexusWorkspaces/emma/cairns/s1", "kind": "spill", "idle_hours": 100},
            {"path": "/Users/person/NexusWorkspaces/emma/scratch/pinned", "kind": "temp", "idle_hours": 100, "has_nexus_keep": True},
        ],
    })
    if not plan["under_pressure"]:
        fail("8% free should trigger pressure")
    if "/Users/person/.ssh" in plan["roots"] or "/" in plan["roots"]:
        fail("forbidden root escaped housekeeping floor")
    if "/Users/person/NexusWorkspaces/emma/build" not in plan["prune"]:
        fail("build dir under disk pressure should prune")
    if "/Users/person/NexusWorkspaces/emma/cairns/s1" in plan["prune"] or "/Users/person/NexusWorkspaces/emma/scratch/pinned" in plan["prune"]:
        fail("pinned/nexus-keep paths must never be pruned")
    if "/Users/person/NexusWorkspaces/emma/.metadata_never_index" not in plan["mdworker_markers"]:
        fail("mdworker marker missing")
