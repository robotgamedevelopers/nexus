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

FORBIDDEN_ROOTS = ["/.ssh", "/.nexus", "/.config", "/Library", "/Music", "/Documents", "/Pictures"]

def _clean_abs_path(path):
    if type(path) != "string" or not path or not path.startswith("/") or ":" in path:
        return ""
    parts = path.split("/")
    clean = []
    for seg in parts:
        if seg == "":
            continue
        if seg == "." or seg == "..":
            return ""
        clean.append(seg)
    if not clean:
        return "/"
    return "/" + "/".join(clean)

def _safe_root(path, home):
    p = _clean_abs_path(path)
    h = _clean_abs_path(home)
    if not p or not h:
        return False
    if p in ["/", "/Users", "/home", h]:
        return False
    for f in FORBIDDEN_ROOTS:
        if p == h + f or p.startswith(h + f + "/"):
            return False
    return True

def plan_housekeeping(context, config = {}):
    home = _clean_abs_path(context.get("home", "/Users/glenn"))
    free_pct = context.get("free_percent", 100)
    free_gib = context.get("free_gib", 1000)
    keep_pins = list(context.get("keep_pins", [])) + list(config.get("keep", []))
    raw_roots = list(context.get("work_roots", [])) + list(config.get("roots", []))
    candidates = context.get("candidates", [])

    roots = []
    for r in raw_roots:
        rn = _clean_abs_path(r)
        if rn and _safe_root(rn, home) and rn not in roots:
            roots.append(rn)

    low_pct = config.get("low_free_percent", DEFAULTS["low_free_percent"])
    low_gib = config.get("low_free_gib", DEFAULTS["low_free_gib"])
    under_pressure = free_pct < low_pct or free_gib < low_gib

    prune = []
    preserved = []
    mdworker_ignore = [r + "/.metadata_never_index" for r in roots]

    for c in candidates:
        p = c.get("path", "")
        pn = _clean_abs_path(p)
        age_h = c.get("idle_hours", 0)
        kind = c.get("kind", "")
        pinned = bool(c.get("has_nexus_keep", False))
        if not pinned and pn:
            for k in keep_pins:
                kn = _clean_abs_path(k)
                if kn and (pn == kn or pn.startswith(kn + "/")):
                    pinned = True
                    break
        in_root = False
        if pn:
            for r in roots:
                if pn.startswith(r + "/"):
                    in_root = True
                    break
        if pinned or not pn or not _safe_root(pn, home) or not in_root:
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

    # Round 2 Finding #10: has_nexus_keep=True must be preserved even when keep_pins is empty
    plan_nopin = plan_housekeeping({
        "home": "/Users/glenn",
        "free_percent": 5,
        "free_gib": 10,
        "keep_pins": [],
        "work_roots": ["/Users/glenn/NexusWorkspaces/emma"],
        "candidates": [
            {"path": "/Users/glenn/NexusWorkspaces/emma/scratch/keepme", "kind": "temp", "idle_hours": 100, "has_nexus_keep": True},
        ],
    })
    if "/Users/glenn/NexusWorkspaces/emma/scratch/keepme" in plan_nopin["prune"]:
        fail("has_nexus_keep must be preserved even when keep_pins is empty")

    # Round 2 Finding #10: trailing-slash home, '..' traversal, and out-of-root candidates must never be accepted/pruned
    plan_bad = plan_housekeeping({
        "home": "/Users/glenn",
        "free_percent": 5,
        "free_gib": 10,
        "keep_pins": [],
        "work_roots": ["/Users/glenn/NexusWorkspaces/emma", "/Users/glenn/", "/Users/glenn/NexusWorkspaces/emma/../../.ssh"],
        "candidates": [
            {"path": "/Users/glenn/", "kind": "temp", "idle_hours": 100},
            {"path": "/Users/glenn/NexusWorkspaces/emma/../../.ssh/id_ed25519", "kind": "temp", "idle_hours": 100},
            {"path": "/tmp/other-ai/build", "kind": "build", "idle_hours": 100},
        ],
    })
    if "/Users/glenn/" in plan_bad["roots"] or "/Users/glenn" in plan_bad["roots"]:
        fail("trailing-slash home escaped _safe_root")
    if len(plan_bad["roots"]) != 1 or plan_bad["roots"][0] != "/Users/glenn/NexusWorkspaces/emma":
        fail("unsafe root escaped housekeeping roots: " + str(plan_bad["roots"]))
    if len(plan_bad["prune"]) != 0:
        fail("unsafe/traversal/out-of-root candidates must never be pruned: " + str(plan_bad["prune"]))
