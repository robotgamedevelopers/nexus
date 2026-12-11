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
    "/.ssh",
    "/.nexus",
    "/.config",
    "/library",
    "/music",
    "/documents",
    "/desktop",
    "/downloads",
    "/pictures",
    "/photos",
    "/movies",
    "/public",
    "/applications",
    "/.trash",
    "/.gnupg",
    "/.aws",
    "/.kube",
    "/.docker",
]

_BAD_CTRL = "\u0000\u0001\u0002\u0003\u0004\u0005\u0006\u0007\u0008\u0009\u000a\u000b\u000c\u000d\u000e\u000f\u0010\u0011\u0012\u0013\u0014\u0015\u0016\u0017\u0018\u0019\u001a\u001b\u001c\u001d\u001e\u001f\u007f"

def _has_ctrl(s):
    for i in range(len(_BAD_CTRL)):
        if _BAD_CTRL[i] in s:
            return True
    return False

def _clean_abs(p):
    if not p or type(p) != "string":
        return ""
    if not p.startswith("/") or ":" in p or "\\" in p or _has_ctrl(p):
        return ""
    if len(p) > 1 and p.endswith("/"):
        p = p.rstrip("/")
        if not p:
            return ""
    pl = p.lower()
    if pl == "/system/volumes/data":
        return "/system/volumes/data"
    if pl.startswith("/system/volumes/data/"):
        p = "/" + p[21:]
    if p != "/":
        for seg in p[1:].split("/"):
            if not seg or seg == "." or seg == "..":
                return ""
    return p

def _expand_clean(raw, home):
    if type(raw) != "string":
        return ""
    p = raw
    if home:
        if p == "~":
            p = home
        elif p.startswith("~/"):
            p = home + p[1:]
    return _clean_abs(p)

def _safe_root(path, home):
    p = _clean_abs(path)
    h = _clean_abs(home)
    if not p or not h:
        return False
    pl = p.lower()
    hl = h.lower()
    if pl in ["/", "/users", "/home", "/volumes", "/system", "/system/volumes", "/system/volumes/data", "/library", "/applications", "/tmp", "/var", "/private", "/private/var", "/private/tmp"]:
        return False
    # Reject home itself and any ancestor of home.
    if hl == pl or hl.startswith(pl + "/"):
        return False
    for f in FORBIDDEN_ROOTS:
        if pl == hl + f or pl.startswith(hl + f + "/"):
            return False
    return True

def plan_housekeeping(context, config = {}):
    if type(context) != "dict" or type(config) != "dict":
        return {"roots": [], "under_pressure": False, "prune": [], "preserved": [], "mdworker_markers": []}
    home = _clean_abs(context.get("home", "/Users/glenn"))
    free_pct = context.get("free_percent", 100)
    free_gib = context.get("free_gib", 1000)
    if type(free_pct) not in ["int", "float"]:
        free_pct = 100
    if type(free_gib) not in ["int", "float"]:
        free_gib = 1000

    raw_keep = list(context.get("keep_pins", [])) + list(config.get("keep", []))
    keep_pins = []
    for rk in raw_keep:
        ck = _expand_clean(rk, home)
        if ck and ck not in keep_pins:
            keep_pins.append(ck)

    raw_roots = list(context.get("work_roots", [])) + list(config.get("roots", []))
    candidates = context.get("candidates", [])

    roots = []
    for raw_r in raw_roots:
        r = _expand_clean(raw_r, home)
        if _safe_root(r, home) and r not in roots:
            roots.append(r)

    low_pct = config.get("low_free_percent", DEFAULTS["low_free_percent"])
    low_gib = config.get("low_free_gib", DEFAULTS["low_free_gib"])
    under_pressure = free_pct < low_pct or free_gib < low_gib

    prune = []
    preserved = []
    mdworker_ignore = [r + "/.metadata_never_index" for r in roots]

    for c in candidates:
        if type(c) != "dict":
            continue
        raw_p = c.get("path", "")
        p = _expand_clean(raw_p, home)
        age_h = c.get("idle_hours", 0)
        kind = c.get("kind", "")
        pinned = bool(c.get("has_nexus_keep", False))
        if p and not pinned:
            pl = p.lower()
            for k in keep_pins:
                kl = k.lower()
                if p == k or p.startswith(k + "/") or (pl.startswith("/users/") and (pl == kl or pl.startswith(kl + "/"))):
                    pinned = True
                    break
        valid_age = type(age_h) in ["int", "float"] and age_h >= 0
        if not p or pinned or not _safe_root(p, home):
            preserved.append(p if p else str(raw_p))
        elif (kind in ["build", "spill", "temp", "tlc"] and valid_age and (age_h >= DEFAULTS["quiet_hours"] or under_pressure)):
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
        "keep_pins": ["/Users/glenn/NexusWorkspaces/emma/cairns/", "~/NexusWorkspaces/emma/pinned_dir"],
        "work_roots": [
            "/Users/glenn/NexusWorkspaces/emma/",
            "/Users/glenn/.ssh",
            "/Users/glenn/",
            "/Users/glenn/NexusWorkspaces/../.ssh",
            "/Users/glenn/documents/foo",
            "/",
        ],
        "candidates": [
            {"path": "/Users/glenn/NexusWorkspaces/emma/build", "kind": "build", "idle_hours": 1},
            {"path": "/Users/glenn/NexusWorkspaces/emma/cairns/s1", "kind": "spill", "idle_hours": 100},
            {"path": "/Users/glenn/NexusWorkspaces/emma/pinned_dir/sub", "kind": "temp", "idle_hours": 100},
            {"path": "/Users/glenn/NexusWorkspaces/emma/scratch/pinned", "kind": "temp", "idle_hours": 100, "has_nexus_keep": True},
            {"path": "/Users/glenn/", "kind": "build", "idle_hours": 100},
            {"path": "/Users/glenn/NexusWorkspaces/../Desktop", "kind": "temp", "idle_hours": 100},
            {"path": "/Users/glenn/NexusWorkspaces/emma/neg_age", "kind": "build", "idle_hours": -1},
        ],
    })
    if not plan["under_pressure"]:
        fail("8% free should trigger pressure")
    for bad_r in ["/Users/glenn/.ssh", "/Users/glenn", "/", "/Users/glenn/NexusWorkspaces/../.ssh", "/Users/glenn/documents/foo"]:
        if bad_r in plan["roots"]:
            fail("forbidden root escaped housekeeping floor: " + bad_r)
    if "/Users/glenn/NexusWorkspaces/emma/build" not in plan["prune"]:
        fail("build dir under disk pressure should prune")
    for keep_p in [
        "/Users/glenn/NexusWorkspaces/emma/cairns/s1",
        "/Users/glenn/NexusWorkspaces/emma/pinned_dir/sub",
        "/Users/glenn/NexusWorkspaces/emma/scratch/pinned",
        "/Users/glenn",
        "/Users/glenn/NexusWorkspaces/../Desktop",
        "/Users/glenn/NexusWorkspaces/emma/neg_age",
    ]:
        if keep_p in plan["prune"]:
            fail("pinned/protected/invalid path must never be pruned: " + keep_p)
    if "/Users/glenn/NexusWorkspaces/emma/.metadata_never_index" not in plan["mdworker_markers"]:
        fail("mdworker marker missing")
