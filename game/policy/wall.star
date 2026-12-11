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
    "/music",
    "/pictures",
    "/photos",
    "/movies",
    "/documents",
    "/desktop",
    "/downloads",
    "/.ssh",
    "/.nexus",
    "/.config/nova-bus",
    "/.config/nova-secrets",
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

def _is_under_or_eq(path, parent, case_insensitive = False):
    path = _clean_abs(path)
    parent = _clean_abs(parent)
    if not path or not parent:
        return False
    if case_insensitive:
        path = path.lower()
        parent = parent.lower()
    if path == parent:
        return True
    if parent == "/":
        return path.startswith("/")
    return path.startswith(parent + "/")

def _is_case_insensitive_path(p):
    pl = p.lower()
    return pl.startswith("/users/") or pl == "/users" or pl.startswith("/library/") or pl == "/library" or pl.startswith("/system/") or pl == "/system" or pl.startswith("/volumes/") or pl == "/volumes"

def _is_safe_path(path, home):
    p = _clean_abs(path)
    h = _clean_abs(home)
    if not p or not h:
        return False
    pl = p.lower()
    hl = h.lower()
    # Never /, ~, or any ancestor of home (/Users, /home, etc.), nor /System, /Library, /Volumes whole.
    if pl in ["/", "/users", "/home", "/volumes", "/system", "/system/volumes", "/system/volumes/data", "/library", "/applications"]:
        return False
    if _is_under_or_eq(hl, pl, case_insensitive = True):
        return False
    for suf in PERSONAL_SUFFIXES:
        if _is_under_or_eq(pl, hl + suf, case_insensitive = True):
            return False
    return True

def _filter_paths(paths, home):
    if type(paths) != "list":
        return []
    h = _clean_abs(home)
    if not h:
        return []
    seen = {}
    out = []
    for raw in paths:
        if type(raw) != "string":
            continue
        p = raw
        if p.startswith("~/"):
            p = h + p[1:]
        elif p == "~":
            p = h
        p = _clean_abs(p)
        if _is_safe_path(p, h) and p not in seen:
            seen[p] = True
            out.append(p)
    return out

def resolve_wall(context, config = {}):
    """Computes safe read/write/egress wall for an AI seat (1st admin seat vs non-admin vs child)."""
    if type(context) != "dict" or type(config) != "dict":
        return {"home": "", "read": [], "write": [], "egress": [], "allow_ssh": False, "allow_secrets_exec": False}
    raw_home = context.get("home", "/Users/glenn")
    home = _clean_abs(raw_home)
    is_admin = bool(context.get("is_admin", False))
    is_child = bool(context.get("is_child", False))
    ai_dirs = context.get("ai_dirs", [])
    temp_dirs = context.get("temp", ["/tmp/nexus"])
    sdks = context.get("sdks", [])
    default_work = [home + "/NexusWorkspaces"] if home else []
    work_roots = config.get("work_roots", default_work)
    extra_reads = config.get("reads", [])

    if type(ai_dirs) != "list":
        ai_dirs = []
    if type(temp_dirs) != "list":
        temp_dirs = []
    if type(sdks) != "list":
        sdks = []
    if type(work_roots) != "list":
        work_roots = []
    if type(extra_reads) != "list":
        extra_reads = []

    write = _filter_paths(ai_dirs + work_roots + temp_dirs, home)
    read = _filter_paths(SYSTEM_READS + sdks + extra_reads + write, home)
    raw_egress = config.get("egress", ["api.anthropic.com:443", "generativelanguage.googleapis.com:443"])
    egress = []
    if type(raw_egress) == "list":
        for e in raw_egress:
            if type(e) == "string" and e and not _has_ctrl(e) and " " not in e:
                egress.append(e)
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
    if type(parent_wall) != "dict" or type(child_request) != "dict":
        return {"ok": False, "reason": "WALL REFUSED: invalid wall request"}

    p_home = _clean_abs(parent_wall.get("home", ""))
    p_read = parent_wall.get("read", [])
    p_write = parent_wall.get("write", [])
    p_egress = parent_wall.get("egress", [])

    if bool(child_request.get("allow_ssh", False)):
        return {"ok": False, "reason": "WALL REFUSED: child subagent cannot enable direct ssh"}
    if bool(child_request.get("allow_secrets_exec", False)):
        return {"ok": False, "reason": "WALL REFUSED: child subagent cannot run secrets.exec"}

    req_write = child_request.get("write", [])
    req_read = child_request.get("read", [])
    req_egress = child_request.get("egress", [])
    if type(req_write) != "list" or type(req_read) != "list" or type(req_egress) != "list":
        return {"ok": False, "reason": "WALL REFUSED: read, write, and egress must be lists"}

    clean_write = []
    for w in req_write:
        cw = _clean_abs(w)
        if not cw or (p_home and not _is_safe_path(cw, p_home)):
            return {"ok": False, "reason": "WALL REFUSED: invalid child write path"}
        matched = False
        for pw in p_write:
            cpw = _clean_abs(pw)
            if cpw and _is_under_or_eq(cw, cpw, _is_case_insensitive_path(cw) or _is_case_insensitive_path(cpw)):
                matched = True
                break
        if not matched:
            return {"ok": False, "reason": "WALL REFUSED: child write path '" + cw + "' widens parent wall"}
        clean_write.append(cw)

    allowed_read = list(p_read) + list(p_write)
    clean_read = []
    for r in req_read:
        cr = _clean_abs(r)
        if not cr or (p_home and not _is_safe_path(cr, p_home)):
            return {"ok": False, "reason": "WALL REFUSED: invalid child read path"}
        matched = False
        for pr in allowed_read:
            cpr = _clean_abs(pr)
            if cpr and _is_under_or_eq(cr, cpr, _is_case_insensitive_path(cr) or _is_case_insensitive_path(cpr)):
                matched = True
                break
        if not matched:
            return {"ok": False, "reason": "WALL REFUSED: child read path '" + cr + "' widens parent wall"}
        clean_read.append(cr)

    clean_egress = []
    for e in req_egress:
        if type(e) != "string" or not e or _has_ctrl(e) or " " in e:
            return {"ok": False, "reason": "WALL REFUSED: invalid child egress entry"}
        if e not in p_egress:
            return {"ok": False, "reason": "WALL REFUSED: child egress '" + e + "' widens parent egress list"}
        clean_egress.append(e)

    return {
        "ok": True,
        "read": clean_read,
        "write": clean_write,
        "egress": clean_egress,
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
    w = resolve_wall(ctx, {"reads": ["/", "/Users", "~/Music", "~/.ssh", "/Library", "/Users/glenn/NexusWorkspaces/../Music", "/Users/glenn/NexusWorkspaces/..", "//Users/glenn", "/Users/glenn/music", "/System/Volumes/Data/Users/glenn/.ssh", "/Users/glenn/.nexus/server"]})
    for bad in ["/", "/Users", "/Users/glenn", "/Users/glenn/Music", "/Users/glenn/.ssh", "/Library", "/Users/glenn/NexusWorkspaces/../Music", "/Users/glenn/NexusWorkspaces/..", "//Users/glenn", "/Users/glenn/music", "/System/Volumes/Data/Users/glenn/.ssh", "/Users/glenn/.nexus/server"]:
        if bad in w["read"] or bad in w["write"]:
            fail("wall_floor failed to drop forbidden path: " + bad)
    if "/Users/glenn/NexusWorkspaces/emma" not in w["write"]:
        fail("AI workspace missing from write list")
    if w["allow_ssh"] or w["allow_secrets_exec"]:
        fail("non-admin wall must forbid ssh and secrets.exec")
    if resolve_wall({"home": "", "ai_dirs": ["/Users/glenn/.ssh"]})["write"]:
        fail("empty home must drop all paths fail-closed")

    # Child subset allowed; widening / traversal / case / control-char attempts refused!
    sub_ok = narrow_child_wall(w, {"read": ["/usr/bin"], "write": ["/Users/glenn/NexusWorkspaces/emma/scratch"], "egress": ["api.anthropic.com:443"]})
    if not sub_ok["ok"]:
        fail("valid child subset should pass")
    sub_bad_w = narrow_child_wall(w, {"read": ["/usr"], "write": ["/Users/glenn/Music"], "egress": []})
    sub_bad_r = narrow_child_wall(w, {"read": ["/etc/passwd"], "write": [], "egress": []})
    sub_bad_s = narrow_child_wall(w, {"read": [], "write": [], "egress": [], "allow_secrets_exec": True})
    sub_bad_trav = narrow_child_wall(w, {"read": [], "write": ["/Users/glenn/NexusWorkspaces/emma/../../Music"], "egress": []})
    sub_bad_dot = narrow_child_wall(w, {"read": ["/Users/glenn/NexusWorkspaces/emma/.."], "write": [], "egress": []})
    sub_bad_ctrl = narrow_child_wall(w, {"read": [], "write": ["/Users/glenn/NexusWorkspaces/emma\n/tmp"], "egress": []})
    sub_bad_type = narrow_child_wall(w, {"read": [], "write": [123], "egress": []})
    if sub_bad_w["ok"] or sub_bad_r["ok"] or sub_bad_s["ok"] or sub_bad_trav["ok"] or sub_bad_dot["ok"] or sub_bad_ctrl["ok"] or sub_bad_type["ok"]:
        fail("child widening/traversal/control-char/type attempt must be refused")
