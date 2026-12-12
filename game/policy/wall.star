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
    "/.nexus",
]

FORBIDDEN_ROOTS_LOWER = [
    "/",
    "/users",
    "/home",
    "/volumes",
    "/system",
    "/library",
]

def _has_control_byte(s):
    for i in range(len(s)):
        ch = s[i]
        if ch < " " or ch == "\x7f":
            return True
    return False

def _norm(p):
    if not p or type(p) != "string":
        return ""
    if not p.startswith("/") or _has_control_byte(p):
        return ""
    parts = []
    for seg in p.split("/"):
        if not seg or seg == ".":
            continue
        if seg == "..":
            return ""
        parts.append(seg)
    if not parts:
        return "/"
    return "/" + "/".join(parts)

def _is_under_or_eq(path, parent):
    path = _norm(path)
    parent = _norm(parent)
    if not path or not parent:
        return False
    pl = path.lower()
    ql = parent.lower()
    if pl == ql:
        return True
    if ql == "/":
        return pl.startswith("/")
    return pl.startswith(ql + "/")

def _is_safe_path(path, home):
    p = _norm(path)
    h = _norm(home)
    if not p or ":" in p:
        return False
    # Never /, ~, or any ancestor of home (/Users, /home, etc.), nor /System, /Library, /Volumes whole.
    if p.lower() in FORBIDDEN_ROOTS_LOWER:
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
    h = _norm(home)
    for raw in paths:
        if type(raw) != "string":
            continue
        p = raw
        if h and p.startswith("~/"):
            p = h + p[1:]
        elif p == "~":
            p = h
        p = _norm(p)
        if _is_safe_path(p, h) and p not in seen:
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
    work_roots = config.get("work_roots", [])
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
    p_read = [_norm(x) for x in parent_wall.get("read", []) if _norm(x)]
    p_write = [_norm(x) for x in parent_wall.get("write", []) if _norm(x)]
    p_egress = parent_wall.get("egress", [])

    if bool(child_request.get("allow_ssh", False)):
        return {"ok": False, "reason": "WALL REFUSED: child subagent cannot enable direct ssh"}
    if bool(child_request.get("allow_secrets_exec", False)):
        return {"ok": False, "reason": "WALL REFUSED: child subagent cannot run secrets.exec"}

    norm_write = []
    for w in child_request.get("write", []):
        if type(w) != "string":
            return {"ok": False, "reason": "WALL REFUSED: child write path must be a string"}
        nw = _norm(w)
        if not nw:
            return {"ok": False, "reason": "WALL REFUSED: invalid child write path " + repr(w)}
        matched = False
        for pw in p_write:
            if _is_under_or_eq(nw, pw):
                matched = True
                break
        if not matched:
            return {"ok": False, "reason": "WALL REFUSED: child write path '" + nw + "' widens parent wall"}
        norm_write.append(nw)

    allowed_read = p_read + p_write
    norm_read = []
    for r in child_request.get("read", []):
        if type(r) != "string":
            return {"ok": False, "reason": "WALL REFUSED: child read path must be a string"}
        nr = _norm(r)
        if not nr:
            return {"ok": False, "reason": "WALL REFUSED: invalid child read path " + repr(r)}
        matched = False
        for pr in allowed_read:
            if _is_under_or_eq(nr, pr):
                matched = True
                break
        if not matched:
            return {"ok": False, "reason": "WALL REFUSED: child read path '" + nr + "' widens parent wall"}
        norm_read.append(nr)

    for e in child_request.get("egress", []):
        if e not in p_egress:
            return {"ok": False, "reason": "WALL REFUSED: child egress '" + str(e) + "' widens parent egress list"}

    return {
        "ok": True,
        "read": norm_read,
        "write": norm_write,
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
    if sub_bad_w["ok"] or sub_bad_r["ok"] or sub_bad_s["ok"]:
        fail("child widening attempt must be refused")

    # Regression tests: dot-dot traversal, double-slash, case-insensitivity, /.nexus, and default work_roots
    w_default = resolve_wall(ctx)
    if "/Users/glenn/NexusWorkspaces" in w_default["write"] or "/Users/glenn/NexusWorkspaces" in w_default["read"]:
        fail("default resolve_wall must not grant access to all of ~/NexusWorkspaces")
    w_explicit = resolve_wall(ctx, {"work_roots": ["/Users/glenn/NexusWorkspaces/shared"]})
    if "/Users/glenn/NexusWorkspaces/shared" not in w_explicit["write"]:
        fail("explicit work_roots config must still be honored")

    w_tricky = resolve_wall(ctx, {"reads": [
        "/Users/glenn/NexusWorkspaces/../.ssh",
        "/Users//glenn/.ssh",
        "/Users/glenn/.SSH",
        "/Users/glenn/music",
        "/library",
        "/Users/glenn/.nexus/server/ais/other",
        "/Users/glenn/.nexus/secrets",
        "/Users/glenn/NexusWorkspaces/emma\x00/.ssh",
    ]})
    for bad in [
        "/Users/glenn/NexusWorkspaces/../.ssh",
        "/Users//glenn/.ssh",
        "/Users/glenn/.ssh",
        "/Users/glenn/.SSH",
        "/Users/glenn/music",
        "/library",
        "/Users/glenn/.nexus/server/ais/other",
        "/Users/glenn/.nexus/secrets",
    ]:
        if bad in w_tricky["read"] or bad in w_tricky["write"]:
            fail("wall_floor failed to drop bypass path: " + bad)

    sub_dotdot_w = narrow_child_wall(w_default, {"read": [], "write": ["/Users/glenn/NexusWorkspaces/emma/../../.ssh"], "egress": []})
    sub_dotdot_r = narrow_child_wall(w_default, {"read": ["/Users/glenn/NexusWorkspaces/emma/../../.nexus/secrets"], "write": [], "egress": []})
    sub_dotdot_tmp = narrow_child_wall(w_default, {"read": [], "write": ["/tmp/emma/.."], "egress": []})
    sub_ctrl = narrow_child_wall(w_default, {"read": ["/usr/bin\n/etc/passwd"], "write": [], "egress": []})
    if sub_dotdot_w["ok"] or sub_dotdot_r["ok"] or sub_dotdot_tmp["ok"] or sub_ctrl["ok"]:
        fail("child dot-dot / control-byte widening attempt must be refused")

    sub_norm = narrow_child_wall(w_default, {"read": ["/usr//bin/."], "write": ["/Users/glenn/NexusWorkspaces/emma//scratch/."], "egress": []})
    if not sub_norm["ok"] or sub_norm["read"] != ["/usr/bin"] or sub_norm["write"] != ["/Users/glenn/NexusWorkspaces/emma/scratch"]:
        fail("narrow_child_wall must return normalized paths")
