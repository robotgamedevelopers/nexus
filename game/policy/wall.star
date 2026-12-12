"""Game Layer S2: per-AI and per-child process wall policy + wallFloor enforcement (docs/design/nexus-2-layers.md)."""

SYSTEM_READS = [
    "/usr",
    "/bin",
    "/sbin",
    "/opt/homebrew",
    "/opt/local",
    "/System/Library",
    "/System/Cryptexes",
    "/System/Volumes/Preboot/Cryptexes",
    "/Library/Developer",
    "/Library/Frameworks",
    "/Library/Java",
    "/private/etc",
    "/dev",
]

PERSONAL_SUFFIXES = [
    "/Music",
    "/Pictures",
    "/Movies",
    "/Documents",
    "/Desktop",
    "/Downloads",
    "/.ssh",
    "/.nexus/secrets",
]

def _norm(p):
    if not p or type(p) != "string":
        return ""
    if len(p) > 1 and p.endswith("/"):
        return p.rstrip("/")
    return p

def _is_under_or_eq(path, parent):
    path = _norm(path)
    parent = _norm(parent)
    if not path or not parent:
        return False
    if path == parent:
        return True
    if parent == "/":
        return path.startswith("/")
    return path.startswith(parent + "/")

def _has_traversal(p):
    if p == "/":
        return False
    for seg in p[1:].split("/"):
        if not seg or seg == "." or seg == "..":
            return True
    return False

def _is_safe_path(path, home):
    p = _norm(path)
    h = _norm(home)
    if not p or not p.startswith("/") or ":" in p or _has_traversal(p):
        return False
    # Never /, ~, or any ancestor of home (/Users, /home, etc.), nor /System, /Library, /Volumes whole.
    if p in ["/", "/Users", "/home", "/Volumes", "/System", "/Library"]:
        return False
    if h and _is_under_or_eq(h, p):
        return False
    for suf in PERSONAL_SUFFIXES:
        if h and _is_under_or_eq(p, h + suf):
            return False
    return True

def _filter_paths(paths, home):
    seen = {}
    out = []
    for raw in paths:
        p = raw
        if home and p.startswith("~/"):
            p = _norm(home) + p[1:]
        elif p == "~":
            p = home
        p = _norm(p)
        if _is_safe_path(p, home) and p not in seen:
            seen[p] = True
            out.append(p)
    return out

def resolve_wall(context, config = {}):
    """Computes safe read/write/egress wall for an AI seat (1st admin seat vs non-admin vs child)."""
    home = _norm(context.get("home", "/Users/glenn"))
    is_admin = bool(context.get("is_admin", False))
    is_child = bool(context.get("is_child", False))
    ai_dirs = context.get("ai_dirs", [])
    temp_dirs = context.get("temp", ["/tmp/nexus"])
    sdks = context.get("sdks", [])
    work_roots = config.get("work_roots", [home + "/NexusWorkspaces"])
    extra_reads = config.get("reads", [])

    write = _filter_paths(ai_dirs + work_roots + temp_dirs, home)
    read = _filter_paths(SYSTEM_READS + sdks + extra_reads + write, home)
    egress = list(config.get("egress", ["api.anthropic.com:443", "generativelanguage.googleapis.com:443"]))
    return {
        "home": home,
        "read": read,
        "write": write,
        "egress": egress,
        "allow_ssh": False,
        "allow_secrets_exec": is_admin and not is_child,
    }

def narrow_child_wall(parent_wall, child_request):
    """Guarantees child wall is strictly a subset of parent_wall; refuses any widening attempt."""
    p_read = parent_wall.get("read", [])
    p_write = parent_wall.get("write", [])
    p_egress = parent_wall.get("egress", [])

    if bool(child_request.get("allow_ssh", False)):
        return {"ok": False, "reason": "WALL REFUSED: child subagent cannot enable direct ssh"}
    if bool(child_request.get("allow_secrets_exec", False)):
        return {"ok": False, "reason": "WALL REFUSED: child subagent cannot run secrets.exec"}

    for w in child_request.get("write", []):
        if not _is_safe_path(w, ""):
            return {"ok": False, "reason": "WALL REFUSED: invalid child write path '" + str(w) + "'"}
        matched = False
        for pw in p_write:
            if _is_under_or_eq(w, pw):
                matched = True
                break
        if not matched:
            return {"ok": False, "reason": "WALL REFUSED: child write path '" + w + "' widens parent wall"}

    allowed_read = p_read + p_write
    for r in child_request.get("read", []):
        if not _is_safe_path(r, ""):
            return {"ok": False, "reason": "WALL REFUSED: invalid child read path '" + str(r) + "'"}
        matched = False
        for pr in allowed_read:
            if _is_under_or_eq(r, pr):
                matched = True
                break
        if not matched:
            return {"ok": False, "reason": "WALL REFUSED: child read path '" + r + "' widens parent wall"}

    for e in child_request.get("egress", []):
        if e not in p_egress:
            return {"ok": False, "reason": "WALL REFUSED: child egress '" + e + "' widens parent egress list"}

    return {
        "ok": True,
        "read": list(child_request.get("read", [])),
        "write": list(child_request.get("write", [])),
        "egress": list(child_request.get("egress", [])),
        "allow_ssh": False,
        "allow_secrets_exec": False,
    }

def test_wall_policy():
    ctx = {
        "home": "/Users/glenn",
        "is_admin": False,
        "is_child": False,
        "ai_dirs": ["/Users/glenn/NexusWorkspaces/emma"],
        "temp": ["/tmp/emma"],
        "sdks": ["/opt/nova/sdk"],
    }
    w = resolve_wall(ctx, {"reads": ["/", "/Users", "~/Music", "~/.ssh", "/Library"]})
    for bad in ["/", "/Users", "/Users/glenn", "/Users/glenn/Music", "/Users/glenn/.ssh", "/Library"]:
        if bad in w["read"] or bad in w["write"]:
            fail("wall_floor failed to drop forbidden path: " + bad)
    if "/Users/glenn/NexusWorkspaces/emma" not in w["write"]:
        fail("AI workspace missing from write list")
    if w["allow_ssh"] or w["allow_secrets_exec"]:
        fail("non-admin wall must forbid ssh and secrets.exec")

    # Child subset allowed; widening refused!
    sub_ok = narrow_child_wall(w, {"read": ["/usr/bin"], "write": ["/Users/glenn/NexusWorkspaces/emma/scratch"], "egress": ["api.anthropic.com:443"]})
    if not sub_ok["ok"]:
        fail("valid child subset should pass")
    sub_bad_w = narrow_child_wall(w, {"read": ["/usr"], "write": ["/Users/glenn/Music"], "egress": []})
    sub_bad_r = narrow_child_wall(w, {"read": ["/etc/passwd"], "write": [], "egress": []})
    sub_bad_s = narrow_child_wall(w, {"read": [], "write": [], "egress": [], "allow_secrets_exec": True})
    sub_trav_w = narrow_child_wall(w, {"read": ["/usr"], "write": ["/Users/glenn/NexusWorkspaces/emma/../../Music"], "egress": []})
    sub_trav_r = narrow_child_wall(w, {"read": ["/usr/../../Users/glenn/.ssh"], "write": [], "egress": []})
    if sub_bad_w["ok"] or sub_bad_r["ok"] or sub_bad_s["ok"] or sub_trav_w["ok"] or sub_trav_r["ok"]:
        fail("child widening attempt must be refused")
