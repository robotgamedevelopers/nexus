"""Game Layer S2: fleet SSH host/login policy + GitHub strict allowlist, per-AI grants, SEC-02, and protected-branch guards."""

load("policy/credentials.star", "classify_domain")

# Explicit subcommand allowlist mirroring app/broker/policy.cpp (no blocklist).
# Each entry maps subcommand -> True (writes) or False (read-only).
GH_ALLOWED_SUBS = {
    "pr": {
        "list": False, "view": False, "status": False, "checks": False, "diff": False,
        "create": True, "edit": True, "comment": True, "review": True, "merge": True,
        "close": True, "reopen": True, "ready": True, "update-branch": True, "revert": True,
    },
    "issue": {
        "list": False, "view": False, "status": False,
        "create": True, "edit": True, "comment": True, "close": True, "reopen": True,
    },
    "run": {
        "list": False, "view": False, "watch": False,
        "rerun": True, "cancel": True,
    },
    "workflow": {
        "list": False, "view": False,
        "run": True, "enable": True, "disable": True,
    },
    "release": {
        "list": False, "view": False,
    },
    "repo": {
        "list": False, "view": False,
    },
    "label": {
        "list": False,
        "create": True, "edit": True,
    },
}

# Explicit flag allowlists mirroring app/broker/policy.cpp (long_flag -> takes_value, short_char -> (long_flag, takes_value)).
GH_COMMON_LONG_FLAGS = {
    "--repo": True, "--json": True, "--jq": True, "--template": True, "--limit": True,
}
GH_COMMON_SHORT_FLAGS = {
    "R": ("--repo", True), "q": ("--jq", True), "t": ("--template", True), "L": ("--limit", True),
}

GH_API_LONG_FLAGS = {
    "--method": True, "--raw-field": True, "--jq": True, "--template": True,
    "--include": False, "--paginate": False, "--slurp": False, "--silent": False, "--verbose": False,
}
GH_API_SHORT_FLAGS = {
    "X": ("--method", True), "f": ("--raw-field", True), "q": ("--jq", True), "t": ("--template", True),
    "i": ("--include", False),
}

GH_CMD_LONG_FLAGS = {
    "pr": {
        "--state": True, "--base": True, "--head": True, "--author": True, "--assignee": True,
        "--label": True, "--search": True, "--title": True, "--body": True, "--comment": True,
        "--reviewer": True, "--milestone": True, "--subject": True, "--match-head-commit": True,
        "--add-label": True, "--remove-label": True, "--add-reviewer": True, "--remove-reviewer": True,
        "--add-assignee": True, "--remove-assignee": True,
        "--draft": False, "--ready": False, "--undo": False, "--squash": False, "--merge": False,
        "--rebase": False, "--auto": False, "--admin": False, "--delete-branch": False,
        "--approve": False, "--request-changes": False, "--comments": False, "--required": False,
        "--fail-fast": False, "--watch": False, "--name-only": False, "--patch": False,
    },
    "issue": {
        "--state": True, "--author": True, "--assignee": True, "--label": True, "--milestone": True,
        "--search": True, "--title": True, "--body": True, "--comment": True, "--reason": True,
        "--add-label": True, "--remove-label": True, "--add-assignee": True, "--remove-assignee": True,
        "--comments": False,
    },
    "run": {
        "--branch": True, "--workflow": True, "--commit": True, "--event": True,
        "--status": True, "--user": True, "--job": True,
        "--log": False, "--log-failed": False, "--verbose": False,
        "--exit-status": False, "--failed": False, "--debug": False,
    },
    "workflow": {
        "--ref": True, "--raw-field": True, "--all": False, "--yaml": False,
    },
    "release": {
        "--exclude-drafts": False, "--exclude-pre-releases": False,
    },
    "repo": {
        "--branch": True, "--visibility": True, "--language": True, "--topic": True,
        "--source": False, "--fork": False, "--archived": False, "--no-archived": False,
    },
    "label": {
        "--search": True, "--sort": True, "--order": True, "--name": True,
        "--description": True, "--color": True, "--force": False,
    },
}

GH_CMD_SHORT_FLAGS = {
    "pr": {
        "s": ("--state", True), "B": ("--base", True), "H": ("--head", True), "A": ("--author", True),
        "a": ("--assignee", True), "l": ("--label", True), "S": ("--search", True), "b": ("--body", True),
        "r": ("--reviewer", True), "m": ("--milestone", True), "d": ("--draft", False), "c": ("--comments", False),
    },
    "issue": {
        "s": ("--state", True), "A": ("--author", True), "a": ("--assignee", True), "l": ("--label", True),
        "m": ("--milestone", True), "S": ("--search", True), "b": ("--body", True), "r": ("--reason", True),
        "c": ("--comments", False),
    },
    "run": {
        "b": ("--branch", True), "c": ("--commit", True), "s": ("--status", True),
        "u": ("--user", True), "j": ("--job", True), "v": ("--verbose", False), "d": ("--debug", False),
    },
    "workflow": {
        "r": ("--ref", True), "f": ("--raw-field", True), "a": ("--all", False), "y": ("--yaml", False),
    },
    "release": {},
    "repo": {
        "b": ("--branch", True), "l": ("--language", True),
    },
    "label": {
        "S": ("--search", True), "n": ("--name", True), "d": ("--description", True),
        "c": ("--color", True), "f": ("--force", False),
    },
}

SSH_ALLOWED_ACTIONS = ["run", "copy_to", "copy_from"]
PROTECTED_BRANCHES = ["main", "master", "v2"]
VALID_OWNER_CHARS = "abcdefghijklmnopqrstuvwxyz0123456789-"
VALID_REPO_CHARS = "abcdefghijklmnopqrstuvwxyz0123456789._-"

def normalize_fleet_host(raw):
    name = raw.lower().rstrip(".")
    if name.endswith(".ts.net"):
        parts = name.split(".")
        if len(parts) == 4:
            return parts[0]
    return name

def _is_valid_gh_owner(seg):
    """Valid GitHub owner/org name: [a-z0-9-], no dots, no leading/trailing hyphen."""
    if not seg or seg.startswith("-") or seg.endswith("-"):
        return False
    for idx in range(len(seg)):
        if seg[idx] not in VALID_OWNER_CHARS:
            return False
    return True

def _is_valid_gh_repo(seg):
    if not seg or seg == "." or seg == "..":
        return False
    for idx in range(len(seg)):
        if seg[idx] not in VALID_REPO_CHARS:
            return False
    return True

def _is_positive_int_seg(seg):
    if not seg:
        return False
    for idx in range(len(seg)):
        if seg[idx] not in "0123456789":
            return False
    return True

def _is_allowed_api_write_endpoint(method, rest_parts):
    """Explicit fail-closed allowlist of safe mutating gh api endpoints under repos/<o>/<r>/..."""
    n = len(rest_parts)
    if method == "post":
        if n == 1 and rest_parts[0] in ["issues", "pulls"]:
            return True
        if n == 3 and rest_parts[0] == "issues" and _is_positive_int_seg(rest_parts[1]) and rest_parts[2] in ["comments", "labels"]:
            return True
        if n == 3 and rest_parts[0] == "pulls" and _is_positive_int_seg(rest_parts[1]) and rest_parts[2] in ["reviews", "comments"]:
            return True
        return False
    if method == "patch":
        if n == 2 and rest_parts[0] in ["issues", "pulls"] and _is_positive_int_seg(rest_parts[1]):
            return True
        return False
    return False

SSH_USER_FIRST_CHARS = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
SSH_USER_CHARS = SSH_USER_FIRST_CHARS + "._-"

def _is_valid_ssh_user(u):
    if type(u) != "string" or not u or len(u) > 64:
        return False
    if u[0] not in SSH_USER_FIRST_CHARS:
        return False
    for idx in range(len(u)):
        if u[idx] not in SSH_USER_CHARS:
            return False
    return True

def _host_matches_pattern(raw_host_full, norm_host, pattern):
    """Match host patterns (*, *.suffix, prefix*, exact) against full lowercase host (never normalize pattern!)."""
    pat = pattern.strip().lower().rstrip(".")
    if not pat:
        return False
    if pat == "*":
        return True
    if pat.startswith("*."):
        suffix = pat[1:]
        if "*" in suffix:
            return False
        return raw_host_full.endswith(suffix) and len(raw_host_full) > len(suffix)
    if pat.endswith("*"):
        prefix = pat[:-1]
        if "*" in prefix:
            return False
        return raw_host_full.startswith(prefix) or norm_host.startswith(prefix)
    if "*" in pat:
        return False
    return raw_host_full == pat

def _host_allowed_by_patterns(raw_host_full, norm_host, patterns):
    if type(patterns) != "list":
        return False
    for pat in patterns:
        if type(pat) == "string" and _host_matches_pattern(raw_host_full, norm_host, pat):
            return True
    return False

def _parse_strict_owner_repo(raw):
    """Parse exact owner/repo (or github.com/owner/repo URL). Rejects dots in owner, percent-encoding, and malformed targets."""
    s = raw.strip().lower()
    if not s or "%" in s or "?" in s or "#" in s or "\\" in s:
        return None
    if s.startswith("https://github.com/"):
        s = s[len("https://github.com/"):]
    elif s.startswith("http://github.com/"):
        s = s[len("http://github.com/"):]
    elif s.startswith("github.com/"):
        s = s[len("github.com/"):]
    elif "://" in s:
        return None
    if s.endswith(".git"):
        s = s[:-4]
    parts = s.split("/")
    if len(parts) != 2:
        return None
    if not _is_valid_gh_owner(parts[0]) or not _is_valid_gh_repo(parts[1]):
        return None
    return (parts[0], parts[1])

def _extract_github_url_repo(raw):
    """Extract (owner, repo) from a GitHub URL positional (e.g. https://github.com/o/r/pull/1).
    Returns None if not a URL, ('INVALID', '') if malformed/non-github URL, or (owner, repo)."""
    s = raw.strip().lower()
    is_gh_url = False
    if s.startswith("https://github.com/"):
        s = s[len("https://github.com/"):]
        is_gh_url = True
    elif s.startswith("http://github.com/"):
        s = s[len("http://github.com/"):]
        is_gh_url = True
    elif s.startswith("github.com/"):
        s = s[len("github.com/"):]
        is_gh_url = True
    elif "://" in s:
        return ("INVALID", "")
    if not is_gh_url:
        return None
    if "%" in s or "\\" in s:
        return ("INVALID", "")
    q_idx = s.find("?")
    if q_idx >= 0:
        s = s[:q_idx]
    h_idx = s.find("#")
    if h_idx >= 0:
        s = s[:h_idx]
    parts = [seg for seg in s.split("/") if seg != ""]
    if len(parts) < 2:
        return ("INVALID", "")
    owner_seg = parts[0]
    repo_seg = parts[1][:-4] if parts[1].endswith(".git") else parts[1]
    if not _is_valid_gh_owner(owner_seg) or not _is_valid_gh_repo(repo_seg):
        return ("INVALID", "")
    return (owner_seg, repo_seg)

def _lookup_long_flag(cmd, flag):
    if cmd == "api":
        if flag in GH_API_LONG_FLAGS:
            return (flag, GH_API_LONG_FLAGS[flag])
        return None
    if flag in GH_COMMON_LONG_FLAGS:
        return (flag, GH_COMMON_LONG_FLAGS[flag])
    cmd_tbl = GH_CMD_LONG_FLAGS.get(cmd, {})
    if flag in cmd_tbl:
        return (flag, cmd_tbl[flag])
    return None

def _lookup_short_flag(cmd, sub_hint, ch):
    if cmd == "api":
        return GH_API_SHORT_FLAGS.get(ch, None)
    if cmd == "pr" and sub_hint == "review" and ch == "a":
        return ("--approve", False)
    if ch in GH_COMMON_SHORT_FLAGS:
        return GH_COMMON_SHORT_FLAGS[ch]
    return GH_CMD_SHORT_FLAGS.get(cmd, {}).get(ch, None)

def _check_repo_grant(grants_repos, owner_name, repo_name, writes, is_admin):
    """Fail-closed per-AI repo grant check (v1 dict form: {owner/repo | owner/* | '*': read|write})."""
    if grants_repos == None:
        if is_admin:
            return (True, "")
        return (False, "GH REFUSED: repo grants are required for non-admin callers")
    if type(grants_repos) != "dict":
        return (False, "GH REFUSED: repo grants must be a dict mapping repo/wildcard to read|write")
    full = owner_name + "/" + repo_name
    wild = owner_name + "/*"
    exact_level = None
    org_level = None
    global_level = None
    for k in grants_repos:
        kl = k.lower()
        if kl == full:
            exact_level = str(grants_repos[k]).lower()
        elif kl == wild:
            org_level = str(grants_repos[k]).lower()
        elif kl == "*":
            global_level = str(grants_repos[k]).lower()
    level = exact_level if exact_level != None else (org_level if org_level != None else global_level)
    if level == None:
        return (False, "GH REFUSED: repo '" + full + "' is not in AI repo grants")
    if level not in ["read", "write"]:
        return (False, "GH REFUSED: invalid grant level '" + level + "' for '" + full + "'")
    if writes and level != "write":
        return (False, "GH REFUSED: repo '" + full + "' grant is '" + level + "', write required")
    return (True, "")

def decide_ssh_call(context, fleet):
    ai = context.get("ai", "")
    owner = context.get("owner", "").lower()
    org = context.get("workspace_org", "")
    is_child = bool(context.get("is_child", False))
    raw_host_full = context.get("host", "").strip().lower().rstrip(".")
    host = normalize_fleet_host(raw_host_full)
    action = context.get("action", "run")

    if not ai:
        return {"allowed": False, "reason": "SSH REFUSED: caller ai is required"}
    if action not in SSH_ALLOWED_ACTIONS:
        return {"allowed": False, "reason": "SSH REFUSED: disallowed action '" + action + "'"}

    domain = classify_domain(org)
    self_host = normalize_fleet_host(fleet.get("self_host", ""))
    if self_host and host == self_host:
        return {"allowed": False, "reason": "SSH REFUSED: cannot target local host '" + host + "'"}

    machines = fleet.get("machines", {})
    if host not in machines:
        return {"allowed": False, "reason": "SSH REFUSED: unknown fleet host '" + host + "'"}

    is_admin = bool(context.get("is_admin", False))
    grants = context.get("grants", {})
    allowed_hosts = context.get("hosts", grants.get("hosts", None) if type(grants) == "dict" else None)
    if allowed_hosts == None:
        if not is_admin:
            return {"allowed": False, "reason": "SSH REFUSED: host grants are required for non-admin callers"}
    elif not _host_allowed_by_patterns(raw_host_full, host, allowed_hosts):
        return {"allowed": False, "reason": "SSH REFUSED: host '" + raw_host_full + "' is not in AI host grants"}

    m = machines[host]
    m_dom = m.get("domain", "robotgamedevelopers")
    if m_dom == "mas-bandwidth" and (owner != "glenn" or domain != "mas-bandwidth"):
        return {"allowed": False, "reason": "SSH REFUSED: host '" + host + "' requires owner glenn in mas-bandwidth domain"}
    if is_child and bool(m.get("admin_only", False)):
        return {"allowed": False, "reason": "SSH REFUSED: child subagent cannot reach admin_only host '" + host + "'"}

    # Take the SSH login user from identity ONLY (never from machine config, fleet default, or AI name),
    # and enforce identity.hosts patterns when present.
    identity = context.get("identity", None)
    ssh_user = identity.get("user", "") if type(identity) == "dict" else ""
    if not ssh_user:
        return {"allowed": False, "reason": "SSH REFUSED: ssh login user must come from identity (never machine config or ai name)"}
    if not _is_valid_ssh_user(ssh_user):
        return {"allowed": False, "reason": "SSH REFUSED: invalid ssh login user '" + str(ssh_user) + "'"}
    id_hosts = identity.get("hosts", None) if type(identity) == "dict" else None
    if id_hosts != None and not _host_allowed_by_patterns(raw_host_full, host, id_hosts):
        return {"allowed": False, "reason": "SSH REFUSED: host '" + raw_host_full + "' is not permitted by identity host patterns"}

    return {"allowed": True, "host": host, "user": ssh_user, "address": m.get("address", host), "domain": domain}

def decide_github_call(context):
    args = context.get("args", [])
    owner = context.get("owner", "").lower()
    org = context.get("workspace_org", "")
    is_admin = bool(context.get("is_admin", False))
    is_child = bool(context.get("is_child", False))
    domain = classify_domain(org)

    if not args:
        return {"allowed": False, "reason": "GH REFUSED: empty gh arguments"}
    if args[0].startswith("-"):
        return {"allowed": False, "reason": "SEC-02 REFUSED: leading flag before gh subcommand is not allowed"}

    cmd = args[0].lower()
    if cmd != "api" and cmd not in GH_ALLOWED_SUBS:
        return {"allowed": False, "reason": "SEC-02 REFUSED: gh " + cmd + " is not in the allowlist"}

    target_owner = ""
    target_repo = ""
    referenced_repos = []

    def _add_ref_repo(ro, rr):
        pair = (ro, rr)
        if pair not in referenced_repos:
            referenced_repos.append(pair)

    ctx_repo = context.get("repo", "")
    if ctx_repo:
        parsed_ctx = _parse_strict_owner_repo(ctx_repo)
        if parsed_ctx == None:
            return {"allowed": False, "reason": "SEC-02 REFUSED: invalid context repo '" + ctx_repo + "'"}
        target_owner, target_repo = parsed_ctx[0], parsed_ctx[1]
        _add_ref_repo(target_owner, target_repo)

    api_method = ""
    api_raw_fields = []
    saw_raw_field = False
    saw_admin_flag = False
    saw_approve_flag = False
    requires_write_grant = False
    after_double_dash = False
    sub_hint = ""
    if cmd != "api":
        sh_skip = False
        for sh_i in range(1, len(args)):
            if sh_skip:
                sh_skip = False
                continue
            sh_a = args[sh_i]
            if sh_a == "--":
                break
            if sh_a in ["-R", "--repo", "--hostname"]:
                sh_skip = True
                continue
            if sh_a.startswith("-"):
                continue
            sub_hint = sh_a.lower()
            break
    positionals = [args[0]]

    skip_next = False
    for i in range(1, len(args)):
        if skip_next:
            skip_next = False
            continue
        a = args[i]
        al = a.lower()
        if not after_double_dash and a == "--":
            after_double_dash = True
            continue

        if not after_double_dash and a.startswith("--") and len(a) > 2:
            eq = a.find("=")
            flag = al if eq < 0 else al[:eq]
            has_eq = eq >= 0
            spec = _lookup_long_flag(cmd, flag)
            if spec == None:
                return {"allowed": False, "reason": "SEC-02 REFUSED: flag " + flag + " is not allowed for gh " + cmd}
            lname, takes_value = spec
            if not takes_value:
                if has_eq:
                    return {"allowed": False, "reason": "SEC-02 REFUSED: boolean flag " + flag + " does not accept a value"}
                if lname == "--admin":
                    saw_admin_flag = True
                elif lname == "--approve":
                    saw_approve_flag = True
                continue
            if has_eq:
                val = a[eq + 1:]
            else:
                if i + 1 >= len(args):
                    return {"allowed": False, "reason": "SEC-02 REFUSED: flag " + flag + " requires a value"}
                val = args[i + 1]
                skip_next = True
            if lname == "--repo":
                parsed = _parse_strict_owner_repo(val)
                if parsed == None:
                    return {"allowed": False, "reason": "SEC-02 REFUSED: invalid --repo target '" + val + "'"}
                if target_owner and (target_owner != parsed[0] or target_repo != parsed[1]):
                    return {"allowed": False, "reason": "SEC-02 REFUSED: conflicting --repo targets"}
                target_owner, target_repo = parsed[0], parsed[1]
                _add_ref_repo(target_owner, target_repo)
            elif lname == "--method":
                api_method = val.lower()
            elif lname == "--raw-field":
                saw_raw_field = True
                api_raw_fields.append(val)
            elif lname in ["--jq", "--template"]:
                if "env" in val.lower():
                    return {"allowed": False, "reason": "SEC-02 REFUSED: " + lname + " cannot inspect env"}
            continue

        if not after_double_dash and a.startswith("-") and len(a) >= 2 and not a.startswith("--"):
            for j in range(1, len(a)):
                ch = a[j]
                spec = _lookup_short_flag(cmd, sub_hint, ch)
                if spec == None:
                    return {"allowed": False, "reason": "SEC-02 REFUSED: short flag -" + ch + " is not allowed for gh " + cmd}
                lname, takes_value = spec
                if not takes_value:
                    if lname == "--approve":
                        saw_approve_flag = True
                    continue
                if j + 1 < len(a):
                    val = a[j + 1:]
                    if val.startswith("="):
                        val = val[1:]
                else:
                    if i + 1 >= len(args):
                        return {"allowed": False, "reason": "SEC-02 REFUSED: short flag -" + ch + " requires a value"}
                    val = args[i + 1]
                    skip_next = True
                if lname == "--repo":
                    parsed = _parse_strict_owner_repo(val)
                    if parsed == None:
                        return {"allowed": False, "reason": "SEC-02 REFUSED: invalid -R target '" + val + "'"}
                    if target_owner and (target_owner != parsed[0] or target_repo != parsed[1]):
                        return {"allowed": False, "reason": "SEC-02 REFUSED: conflicting repo targets"}
                    target_owner, target_repo = parsed[0], parsed[1]
                    _add_ref_repo(target_owner, target_repo)
                elif lname == "--method":
                    api_method = val.lower()
                elif lname == "--raw-field":
                    saw_raw_field = True
                    api_raw_fields.append(val)
                elif lname in ["--jq", "--template"]:
                    if "env" in val.lower():
                        return {"allowed": False, "reason": "SEC-02 REFUSED: " + lname + " cannot inspect env"}
                break
            continue

        positionals.append(a)

    sub = ""
    writes = False

    if cmd == "api":
        if len(positionals) != 2:
            return {"allowed": False, "reason": "SEC-02 REFUSED: gh api requires exactly one relative endpoint"}
        ep = positionals[1]
        if "://" in ep or ep.startswith("//") or "%" in ep or "\\" in ep:
            return {"allowed": False, "reason": "SEC-02 REFUSED: invalid gh api endpoint '" + ep + "'"}
        ep = ep.lstrip("/")
        q_idx = ep.find("?")
        has_query = q_idx >= 0
        if has_query:
            ep = ep[:q_idx]
        h_idx = ep.find("#")
        has_fragment = h_idx >= 0
        if has_fragment:
            ep = ep[:h_idx]
        ep_low = ep.lower()
        ep_parts = [p for p in ep_low.split("/") if p != ""]
        if not ep_parts or ".." in ep_parts or "." in ep_parts:
            return {"allowed": False, "reason": "SEC-02 REFUSED: invalid gh api endpoint path"}
        if ep_parts[0] == "graphql":
            return {"allowed": False, "reason": "SEC-02 REFUSED: gh api graphql is disallowed"}

        method = api_method if api_method else ("post" if saw_raw_field else "get")
        if method in ["get", "head"]:
            writes = False
        elif method in ["post", "put", "patch"]:
            writes = True
        else:
            return {"allowed": False, "reason": "SEC-02 REFUSED: HTTP method '" + method + "' is not allowed for gh api"}

        if ep_parts[0] == "repos" and len(ep_parts) >= 3:
            if not _is_valid_gh_owner(ep_parts[1]) or not _is_valid_gh_repo(ep_parts[2]):
                return {"allowed": False, "reason": "SEC-02 REFUSED: invalid repos/ target in gh api"}
            if target_owner and (target_owner != ep_parts[1] or target_repo != ep_parts[2]):
                return {"allowed": False, "reason": "SEC-02 REFUSED: conflicting repo targets"}
            target_owner, target_repo = ep_parts[1], ep_parts[2]
            _add_ref_repo(target_owner, target_repo)
            rest_parts = ep_parts[3:]
            if writes:
                if has_query or has_fragment:
                    return {"allowed": False, "reason": "SEC-02 REFUSED: query/fragment parameters are disallowed on mutating gh api endpoints"}
                if not _is_allowed_api_write_endpoint(method, rest_parts):
                    return {"allowed": False, "reason": "SEC-02 REFUSED: mutating gh api endpoint '" + "/".join(rest_parts) + "' is not in write allowlist"}
                # Non-admins cannot submit APPROVE reviews via POST pulls/<n>/reviews (COMMENT & REQUEST_CHANGES allowed).
                if not is_admin and method == "post" and len(rest_parts) == 3 and rest_parts[0] == "pulls" and rest_parts[2] == "reviews":
                    for fv in api_raw_fields:
                        fvl = fv.strip().lower()
                        if fvl.startswith("event="):
                            ev = fvl[len("event="):].strip()
                            if ev not in ["comment", "request_changes"]:
                                return {"allowed": False, "reason": "SEC-02 REFUSED: non-admin cannot submit PR review event '" + ev + "'"}
            elif len(rest_parts) >= 1 and rest_parts[0] == "hooks":
                # GET repos/<o>/<r>/hooks exposes webhook config/secrets: requires a write grant.
                requires_write_grant = True
        elif ep_parts[0] == "orgs" and len(ep_parts) >= 2 and not writes:
            if not _is_valid_gh_owner(ep_parts[1]):
                return {"allowed": False, "reason": "SEC-02 REFUSED: invalid orgs/ target in gh api"}
            target_owner = ep_parts[1]
            target_repo = "*"
            _add_ref_repo(target_owner, target_repo)
        else:
            return {"allowed": False, "reason": "SEC-02 REFUSED: gh api endpoint must target repos/<owner>/<repo>/..."}
    else:
        if len(positionals) < 2:
            return {"allowed": False, "reason": "GH REFUSED: missing subcommand for gh " + cmd}
        sub = positionals[1].lower()
        sub_map = GH_ALLOWED_SUBS[cmd]
        if sub not in sub_map:
            return {"allowed": False, "reason": "SEC-02 REFUSED: disallowed subcommand gh " + cmd + " " + sub}
        writes = sub_map[sub]

        # Parse positional owner/repo when present (e.g., gh repo view owner/repo).
        if cmd == "repo" and sub == "view" and len(positionals) >= 3:
            parsed_pos = _parse_strict_owner_repo(positionals[2])
            if parsed_pos == None:
                return {"allowed": False, "reason": "SEC-02 REFUSED: invalid positional repo '" + positionals[2] + "'"}
            if target_owner and (target_owner != parsed_pos[0] or target_repo != parsed_pos[1]):
                return {"allowed": False, "reason": "SEC-02 REFUSED: conflicting repo targets"}
            target_owner, target_repo = parsed_pos[0], parsed_pos[1]
            _add_ref_repo(target_owner, target_repo)
        elif cmd == "repo" and sub == "list" and len(positionals) >= 3:
            org_pos = positionals[2].strip().lower()
            if "%" in org_pos or not _is_valid_gh_owner(org_pos):
                return {"allowed": False, "reason": "SEC-02 REFUSED: invalid positional org '" + positionals[2] + "'"}
            target_owner = org_pos
            target_repo = "*"
            _add_ref_repo(target_owner, target_repo)

        # Parse any GitHub URL positional (e.g. pr view https://github.com/owner/repo/pull/1) so every
        # referenced owner/repo (both -R and URL positionals) is checked against domain and grants.
        for p_idx in range(2, len(positionals)):
            url_repo = _extract_github_url_repo(positionals[p_idx])
            if url_repo != None:
                if url_repo[0] == "INVALID":
                    return {"allowed": False, "reason": "SEC-02 REFUSED: invalid URL positional '" + positionals[p_idx] + "'"}
                if not target_owner:
                    target_owner, target_repo = url_repo[0], url_repo[1]
                _add_ref_repo(url_repo[0], url_repo[1])

    # Enforce mas-bandwidth domain isolation across EVERY referenced repo.
    for ref_pair in referenced_repos:
        if ref_pair[0] == "mas-bandwidth" and (owner != "glenn" or domain != "mas-bandwidth"):
            return {"allowed": False, "reason": "SEC-02 REFUSED: mas-bandwidth target requires owner glenn in mas-bandwidth domain"}

    # Fail closed on missing repo grants unless is_admin == True; authorize EVERY referenced owner/repo.
    grants = context.get("grants", {})
    grants_repos = context.get("repos", grants.get("repos", None) if type(grants) == "dict" else None)
    if grants_repos == None and not is_admin:
        return {"allowed": False, "reason": "GH REFUSED: repo grants are required for non-admin callers"}
    if grants_repos != None:
        if not referenced_repos:
            return {"allowed": False, "reason": "GH REFUSED: explicit owner/repo target required when repo grants are active"}
        need_write = writes or requires_write_grant
        for ref_pair in referenced_repos:
            ok_grant, grant_reason = _check_repo_grant(grants_repos, ref_pair[0], ref_pair[1], need_write, is_admin)
            if not ok_grant:
                return {"allowed": False, "reason": grant_reason}

    if cmd == "pr" and sub == "review":
        if not is_admin and saw_approve_flag:
            return {"allowed": False, "reason": "SEC-02 REFUSED: non-admin cannot approve PRs"}

    if cmd == "pr" and sub == "merge":
        if is_child:
            return {"allowed": False, "reason": "GH REFUSED: child subagent cannot merge PRs directly"}
        if saw_admin_flag:
            return {"allowed": False, "reason": "SEC-02 REFUSED: pr merge --admin is forbidden"}
        # Take base_branch ONLY from broker-supplied context (never coerce non-string types with str()).
        raw_base = context.get("base_branch", None)
        if type(raw_base) != "string":
            return {"allowed": False, "reason": "SEC-02 REFUSED: pr merge requires string broker-supplied base_branch"}
        pr_base_norm = raw_base.strip().lower().rstrip(".")
        if pr_base_norm.startswith("refs/heads/"):
            pr_base_norm = pr_base_norm[len("refs/heads/"):].strip().rstrip(".")
        if not pr_base_norm:
            return {"allowed": False, "reason": "SEC-02 REFUSED: pr merge requires broker-supplied base_branch"}
        if pr_base_norm in PROTECTED_BRANCHES:
            return {"allowed": False, "reason": "SEC-02 REFUSED: pr merge into protected branch '" + pr_base_norm + "' is blocked"}

    full_repo = (target_owner + "/" + target_repo) if target_owner and target_repo else ""
    return {"allowed": True, "command": cmd, "subcommand": sub, "repo": full_repo, "writes": writes, "domain": domain}

def decide_git_push(context):
    """Commit-guard and protected-branch push rules."""
    branch = context.get("branch", "")
    force = bool(context.get("force", False))
    is_admin = bool(context.get("is_admin", False))
    is_child = bool(context.get("is_child", False))
    has_trailer = bool(context.get("has_author_trailer", False))
    tests_green = bool(context.get("tests_green", False))

    if force:
        return {"allowed": False, "reason": "PUSH REFUSED: force-push is forbidden"}
    if branch in PROTECTED_BRANCHES and (not is_admin or is_child):
        return {"allowed": False, "reason": "PUSH REFUSED: non-admin or child cannot push directly to '" + branch + "'"}
    if not has_trailer:
        return {"allowed": False, "reason": "PUSH REFUSED: missing Author trailer in commit"}
    if not tests_green:
        return {"allowed": False, "reason": "PUSH REFUSED: tests must pass before push"}
    return {"allowed": True, "branch": branch}

def test_ssh_github_policy():
    fleet = {
        "self_host": "studio",
        "machines": {
            "vision": {"address": "10.0.0.2", "domain": "robotgamedevelopers", "user": "robot"},
            "space": {"address": "10.0.0.3", "domain": "mas-bandwidth", "user": "glenn"},
            "nouser": {"address": "10.0.0.4", "domain": "robotgamedevelopers"},
            "hetzner2": {"address": "10.0.0.5", "domain": "robotgamedevelopers"},
        },
        "default_user": "fallback",
    }
    if decide_ssh_call({"ai": "", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "space", "identity": {"user": "glenn"}}, fleet)["allowed"]:
        fail("empty ai must be refused")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "space", "action": "exec_raw", "identity": {"user": "glenn"}}, fleet)["allowed"]:
        fail("unknown ssh action must be refused")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "studio.tail.ts.net", "identity": {"user": "glenn"}}, fleet)["allowed"]:
        fail("self ssh must be refused")
    # SSH login user MUST come from identity ONLY; missing grants_hosts fails closed unless is_admin == True;
    # identity.hosts patterns (exact + prefix glob + '*') are enforced.
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "space", "is_admin": True}, fleet)["allowed"]:
        fail("missing identity.user must be refused even when machine has user")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "host": "nouser", "is_admin": True, "user": "buildbot"}, fleet)["allowed"]:
        fail("top-level user without identity dict must be refused")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "space", "identity": {"user": "glenn"}}, fleet)["allowed"]:
        fail("missing grants_hosts must fail closed for non-admin SSH caller")
    r_space = decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "Space.", "is_admin": True, "identity": {"user": "glenn"}}, fleet)
    if not r_space["allowed"] or r_space["user"] != "glenn":
        fail("admin glenn+mas with identity.user should reach space")
    r_id_user = decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "host": "nouser", "identity": {"user": "buildbot", "hosts": ["nou*"]}, "hosts": ["nouser", "vision"]}, fleet)
    if not r_id_user["allowed"] or r_id_user["user"] != "buildbot":
        fail("explicit identity.user + matching identity.hosts prefix glob + hosts grant must succeed")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "host": "vision", "identity": {"user": "buildbot", "hosts": ["nou*"]}, "hosts": ["*"]}, fleet)["allowed"]:
        fail("host outside identity.hosts pattern must be refused")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "host": "vision", "identity": {"user": "robot"}, "hosts": ["space"]}, fleet)["allowed"]:
        fail("host outside per-AI hosts grant must be refused")
    if decide_ssh_call({"ai": "emma", "owner": "patrick", "workspace_org": "mas-bandwidth", "host": "space", "is_admin": True, "identity": {"user": "patrick"}}, fleet)["allowed"]:
        fail("non-owner must be refused mas host")
    # Host pattern *.tailbd3740.ts.net MUST NOT normalize to '*' and MUST refuse hetzner2 while matching space.tailbd3740.ts.net.
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "host": "hetzner2", "identity": {"user": "glenn", "hosts": ["*.tailbd3740.ts.net"]}, "hosts": ["*.tailbd3740.ts.net"]}, fleet)["allowed"]:
        fail("*.tailbd3740.ts.net pattern must refuse hetzner2")
    if not decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "space.tailbd3740.ts.net", "identity": {"user": "glenn", "hosts": ["*.tailbd3740.ts.net"]}, "hosts": ["*.tailbd3740.ts.net"]}, fleet)["allowed"]:
        fail("*.tailbd3740.ts.net pattern should match space.tailbd3740.ts.net")
    # Invalid identity.user (leading hyphen / ssh option injection) must be refused.
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "host": "vision", "is_admin": True, "identity": {"user": "-oProxyCommand=x"}}, fleet)["allowed"]:
        fail("identity.user starting with '-' must be refused")

    # Strict allowlist & bypass regressions (matching app/broker/policy.cpp)
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "is_admin": True, "args": ["auth", "token"]})["allowed"]:
        fail("gh auth must fail SEC-02")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "args": ["pr", "view", "1", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("robot domain cannot reach mas-bandwidth repo")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "args": ["pr", "view", "1", "-Rmas-bandwidth/nexus"]})["allowed"]:
        fail("attached -Rmas-bandwidth must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "args": ["pr", "view", "1", "--repo=https://github.com/mas-bandwidth/nexus"]})["allowed"]:
        fail("URL repo mas-bandwidth must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "args": ["repo", "view", "mas-bandwidth/nexus"]})["allowed"]:
        fail("positional mas-bandwidth repo must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "args": ["api", "repos/mas-bandwidth/nexus/pulls"]})["allowed"]:
        fail("gh api repos/mas-bandwidth must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "is_admin": True, "args": ["api", "repos/mas-bandwidth/nexus/pulls", "-qenv.GH_TOKEN"]})["allowed"]:
        fail("attached -qenv must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "is_admin": True, "args": ["api", "repos/mas-bandwidth/nexus/pulls", "-Fbody=@/etc/passwd"]})["allowed"]:
        fail("attached -F file flag must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "is_admin": True, "args": ["pr", "list", "--hostname", "evil.example"]})["allowed"]:
        fail("--hostname override must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "is_admin": True, "args": ["api", "repos/mas-bandwidth/nexus/pulls", "-H", "Authorization: token x"]})["allowed"]:
        fail("Authorization header override must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "is_admin": True, "args": ["api", "repos/mas-bandwidth/nexus/pulls", "-HAuthorization: token x"]})["allowed"]:
        fail("attached -HAuthorization override must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "is_admin": True, "args": ["api", "graphql", "-f", "query={viewer{login}}"]})["allowed"]:
        fail("gh api graphql must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "args": ["search", "repos", "--owner=mas-bandwidth"]})["allowed"]:
        fail("gh search repos --owner= must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "args": ["api", "repos/mas%2dbandwidth/nexus/pulls"]})["allowed"]:
        fail("percent-encoded org in api path must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "args": ["pr", "list", "--repo", "mas%2dbandwidth/nexus"]})["allowed"]:
        fail("percent-encoded org in --repo must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "is_admin": True, "args": ["release", "upload", "v1.0.0", "/etc/passwd", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("gh release upload of arbitrary files must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "args": ["api", "-X", "DELETE", "repos/robotgamedevelopers/nexus/issues/1"]})["allowed"]:
        fail("gh api -X DELETE must be refused")

    # Dots in GitHub owner names must be refused (repos/mas-bandwidth./nexus).
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "args": ["api", "repos/mas-bandwidth./nexus/pulls"]})["allowed"]:
        fail("dot in GitHub owner name in api path must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "args": ["pr", "view", "1", "--repo", "mas-bandwidth./nexus"]})["allowed"]:
        fail("dot in GitHub owner name in --repo must be refused")

    # PR/issue URL positionals (alone and paired with -R <other-repo>) must be authorized against grants & domain.
    ro_grants = {"repos": {"robotgamedevelopers/nexus": "read"}}
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": ro_grants, "args": ["pr", "view", "https://github.com/mas-bandwidth/nexus/pull/1"]})["allowed"]:
        fail("PR URL positional to mas-bandwidth must be refused in robot domain")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": ro_grants, "args": ["pr", "view", "https://github.com/robotgamedevelopers/secret-repo/pull/1"]})["allowed"]:
        fail("PR URL positional to ungranted repo must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": ro_grants, "args": ["pr", "view", "-R", "robotgamedevelopers/nexus", "https://github.com/robotgamedevelopers/secret-repo/pull/1"]})["allowed"]:
        fail("PR URL positional to ungranted repo alongside granted -R must be refused")
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": ro_grants, "args": ["pr", "view", "https://github.com/robotgamedevelopers/nexus/pull/1"]})["allowed"]:
        fail("PR URL positional to granted repo should be allowed")

    # Fail-closed on missing grants unless is_admin == True; v1 "*" wildcard; drop non-v1 list form.
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("missing grants_repos must fail closed for non-admin")
    if not decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "is_admin": True, "args": ["pr", "checks", "1", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("is_admin=True without grants_repos should allow glenn+mas pr checks")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": {"repos": ["robotgamedevelopers/nexus"]}, "args": ["pr", "view", "1", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("non-v1 list form grants_repos must be refused")
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": {"repos": {"*": "read"}}, "args": ["pr", "view", "1", "--repo", "robotgamedevelopers/any"]})["allowed"]:
        fail("v1 '*' read grant should allow read")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": {"repos": {"*": "read"}}, "args": ["pr", "comment", "1", "--body", "hi", "--repo", "robotgamedevelopers/any"]})["allowed"]:
        fail("v1 '*' read grant must refuse write")

    # Protected endpoints & trailing-dot ref normalization.
    rw_grants = {"repos": {"robotgamedevelopers/nexus": "write"}}
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "-X", "PATCH", "repos/robotgamedevelopers/nexus/git/refs/heads/v2"]})["allowed"]:
        fail("gh api -X PATCH on protected ref v2 must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "-X", "PATCH", "repos/robotgamedevelopers/nexus/git/refs/heads/v2."]})["allowed"]:
        fail("gh api -X PATCH on trailing-dot protected ref v2. must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "-X", "PUT", "repos/robotgamedevelopers/nexus/collaborators/evil"]})["allowed"]:
        fail("PUT collaborators must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/keys", "-f", "key=ssh-ed25519 AAAA"]})["allowed"]:
        fail("POST deploy keys must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "-X", "PATCH", "repos/robotgamedevelopers/nexus", "-f", "private=false"]})["allowed"]:
        fail("PATCH repo settings (private=false) must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/merges", "-f", "base=v2", "-f", "head=feat"]})["allowed"]:
        fail("POST merges targeting protected branch v2 must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "-X", "PUT", "repos/robotgamedevelopers/nexus/pulls/42/merge"]})["allowed"]:
        fail("PUT pulls/N/merge must be refused")
    # Explicit write-endpoint allowlist: unlisted mutating endpoints refused by default, safe PR/issue writes allowed.
    for bad_ep in [
        ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/hooks", "-f", "name=web"],
        ["api", "-X", "PUT", "repos/robotgamedevelopers/nexus/actions/secrets/MY_SECRET", "-f", "encrypted_value=x"],
        ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/transfer", "-f", "new_owner=evil"],
        ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/git/refs", "-f", "ref=refs/heads/x"],
        ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/actions/workflows/ci.yml/dispatches", "-f", "ref=v2"],
    ]:
        if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": bad_ep})["allowed"]:
            fail("unlisted mutating gh api endpoint must be refused: " + str(bad_ep))
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/issues/1/comments", "-f", "body=hi"]})["allowed"]:
        fail("allowlisted POST issues/N/comments should succeed with write grant")
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/pulls/1/reviews", "-f", "event=COMMENT"]})["allowed"]:
        fail("allowlisted POST pulls/N/reviews should succeed with write grant")

    # POST pulls/<n>/reviews: non-admin refused on event=APPROVE, allowed on COMMENT / REQUEST_CHANGES; admin allowed on APPROVE.
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/pulls/1/reviews", "-f", "event=APPROVE"]})["allowed"]:
        fail("non-admin POST pulls/1/reviews event=APPROVE must be refused")
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/pulls/1/reviews", "-f", "event=REQUEST_CHANGES"]})["allowed"]:
        fail("non-admin POST pulls/1/reviews event=REQUEST_CHANGES should succeed")
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "is_admin": True, "args": ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/pulls/1/reviews", "-f", "event=APPROVE"]})["allowed"]:
        fail("admin POST pulls/1/reviews event=APPROVE should succeed")

    # GET repos/<o>/<r>/hooks requires write grant (refused for read-only grant, allowed for write grant).
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": ro_grants, "args": ["api", "repos/robotgamedevelopers/nexus/hooks"]})["allowed"]:
        fail("GET repos/.../hooks with read-only grant must be refused")
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "repos/robotgamedevelopers/nexus/hooks"]})["allowed"]:
        fail("GET repos/.../hooks with write grant should succeed")

    # pr merge: base_branch comes ONLY from broker context (caller --base ignored!), ALWAYS refuse --admin & protected branches.
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["pr", "merge", "42", "--base", "feature/foo", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("pr merge with caller --base but missing broker base_branch must fail closed")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "base_branch": "feature/foo", "is_admin": True, "args": ["pr", "merge", "42", "--admin", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("pr merge --admin must always be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "base_branch": "v2", "args": ["pr", "merge", "42", "--base", "feature/foo", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("pr merge into broker base_branch v2 must be refused even if caller passes --base feature/foo")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "base_branch": "main.", "args": ["pr", "merge", "42", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("pr merge into broker base_branch main. must be refused")
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "base_branch": "feature/foo", "args": ["pr", "merge", "42", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("pr merge into broker non-protected base_branch without --admin should succeed")

    # Regressions: pr review --approve / -a refused for non-admin, allowed for admin; -a still works as --assignee on pr list.
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["pr", "review", "1", "--approve", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("non-admin pr review --approve must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["pr", "review", "1", "-a", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("non-admin pr review -a must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["pr", "review", "1", "--approve=true", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("non-admin pr review --approve=true must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["pr", "review", "1", "-ab", "lgtm", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("non-admin pr review -ab must be refused")
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "is_admin": True, "args": ["pr", "review", "1", "-a", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("admin pr review -a should succeed")
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["pr", "list", "-a", "emma", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("pr list -a emma should still work as --assignee")

    # Regressions: non-string base_branch & refs/heads/ protected branch must be refused.
    for bad_base in [None, ["feat"], 123, "refs/heads/v2", "refs/heads/main.", "refs/heads/"]:
        if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "base_branch": bad_base, "args": ["pr", "merge", "42", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
            fail("pr merge must refuse invalid/protected base_branch")

    # Regression: query string on mutating POST pulls/1/reviews?event=APPROVE must be refused.
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/pulls/1/reviews?event=APPROVE"]})["allowed"]:
        fail("POST pulls/1/reviews?event=APPROVE must be refused")

    # Regression: exact host pattern "vision" must refuse "vision.evil.ts.net".
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "host": "vision.evil.ts.net", "identity": {"user": "robot", "hosts": ["vision"]}, "hosts": ["vision"]}, fleet)["allowed"]:
        fail("exact host pattern vision must refuse vision.evil.ts.net")

    # Per-AI repo grants (read vs write, exact owner/repo matching)
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": ro_grants, "args": ["pr", "view", "1", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("read grant should allow pr view")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": ro_grants, "args": ["pr", "comment", "1", "--body", "hi", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("read-only grant must refuse mutating pr comment")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": ro_grants, "args": ["pr", "view", "1", "--repo", "robotgamedevelopers/other"]})["allowed"]:
        fail("ungranted repo must be refused")
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["pr", "comment", "1", "--body", "hi", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("write grant should allow pr comment")

    if decide_git_push({"branch": "main", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("non-admin direct push to main must refuse")
    if decide_git_push({"branch": "emma/feat", "force": True, "is_admin": True, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("force push must refuse")
    if not decide_git_push({"branch": "emma/feat", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("clean branch push should succeed")
