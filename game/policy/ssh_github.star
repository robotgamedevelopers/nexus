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
VALID_IDENT_CHARS = "abcdefghijklmnopqrstuvwxyz0123456789._-"

def normalize_fleet_host(raw):
    name = raw.lower().rstrip(".")
    if name.endswith(".ts.net"):
        parts = name.split(".")
        if len(parts) == 4:
            return parts[0]
    return name

def _is_valid_gh_ident(seg):
    if not seg or seg == "." or seg == "..":
        return False
    for idx in range(len(seg)):
        if seg[idx] not in VALID_IDENT_CHARS:
            return False
    return True

def _parse_strict_owner_repo(raw):
    """Parse exact owner/repo (or github.com/owner/repo URL). Rejects percent-encoding and malformed targets."""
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
    if not _is_valid_gh_ident(parts[0]) or not _is_valid_gh_ident(parts[1]):
        return None
    return (parts[0], parts[1])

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

def _lookup_short_flag(cmd, ch):
    if cmd == "api":
        return GH_API_SHORT_FLAGS.get(ch, None)
    if ch in GH_COMMON_SHORT_FLAGS:
        return GH_COMMON_SHORT_FLAGS[ch]
    return GH_CMD_SHORT_FLAGS.get(cmd, {}).get(ch, None)

def _check_repo_grant(grants_repos, owner_name, repo_name, writes):
    """Enforce per-AI repo grants when provided: dict {owner/repo: read|write} or list [owner/repo]."""
    if grants_repos == None:
        return (True, "")
    full = owner_name + "/" + repo_name
    wild = owner_name + "/*"
    if type(grants_repos) == "list":
        allowed_list = [r.lower() for r in grants_repos]
        if full in allowed_list or wild in allowed_list:
            return (True, "")
        return (False, "GH REFUSED: repo '" + full + "' is not in AI repo grants")
    if type(grants_repos) == "dict":
        level = None
        for k in grants_repos:
            kl = k.lower()
            if kl == full:
                level = str(grants_repos[k]).lower()
                break
            if kl == wild and level == None:
                level = str(grants_repos[k]).lower()
        if level == None:
            return (False, "GH REFUSED: repo '" + full + "' is not in AI repo grants")
        if writes and level != "write":
            return (False, "GH REFUSED: repo '" + full + "' grant is '" + level + "', write required")
        if level not in ["read", "write"]:
            return (False, "GH REFUSED: invalid grant level '" + level + "' for '" + full + "'")
        return (True, "")
    return (False, "GH REFUSED: invalid repo grants configuration")

def decide_ssh_call(context, fleet):
    ai = context.get("ai", "")
    owner = context.get("owner", "").lower()
    org = context.get("workspace_org", "")
    is_child = bool(context.get("is_child", False))
    host = normalize_fleet_host(context.get("host", ""))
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

    grants = context.get("grants", {})
    allowed_hosts = context.get("hosts", grants.get("hosts", None) if type(grants) == "dict" else None)
    if allowed_hosts != None:
        norm_allowed = [normalize_fleet_host(h) for h in allowed_hosts]
        if host not in norm_allowed:
            return {"allowed": False, "reason": "SSH REFUSED: host '" + host + "' is not in AI host grants"}

    m = machines[host]
    m_dom = m.get("domain", "robotgamedevelopers")
    if m_dom == "mas-bandwidth" and (owner != "glenn" or domain != "mas-bandwidth"):
        return {"allowed": False, "reason": "SSH REFUSED: host '" + host + "' requires owner glenn in mas-bandwidth domain"}
    if is_child and bool(m.get("admin_only", False)):
        return {"allowed": False, "reason": "SSH REFUSED: child subagent cannot reach admin_only host '" + host + "'"}

    # Never use the AI name as the SSH login user: resolve from explicit identity or fleet machine config.
    ssh_user = context.get("user", "")
    if not ssh_user and type(grants) == "dict":
        ssh_user = grants.get("user", "")
    if not ssh_user:
        ssh_user = m.get("user", "")
    if not ssh_user:
        ssh_user = fleet.get("default_user", "")
    if not ssh_user:
        return {"allowed": False, "reason": "SSH REFUSED: ssh login user is required (never defaults to ai name)"}

    return {"allowed": True, "host": host, "user": ssh_user, "address": m.get("address", host), "domain": domain}

def decide_github_call(context):
    args = context.get("args", [])
    owner = context.get("owner", "").lower()
    org = context.get("workspace_org", "")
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
    ctx_repo = context.get("repo", "")
    if ctx_repo:
        parsed_ctx = _parse_strict_owner_repo(ctx_repo)
        if parsed_ctx == None:
            return {"allowed": False, "reason": "SEC-02 REFUSED: invalid context repo '" + ctx_repo + "'"}
        target_owner = parsed_ctx[0]
        target_repo = parsed_ctx[1]

    api_method = ""
    saw_raw_field = False
    after_double_dash = False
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
            elif lname == "--method":
                api_method = val.lower()
            elif lname == "--raw-field":
                saw_raw_field = True
            elif lname in ["--jq", "--template"]:
                if "env" in val.lower():
                    return {"allowed": False, "reason": "SEC-02 REFUSED: " + lname + " cannot inspect env"}
            continue

        if not after_double_dash and a.startswith("-") and len(a) >= 2 and not a.startswith("--"):
            for j in range(1, len(a)):
                ch = a[j]
                spec = _lookup_short_flag(cmd, ch)
                if spec == None:
                    return {"allowed": False, "reason": "SEC-02 REFUSED: short flag -" + ch + " is not allowed for gh " + cmd}
                lname, takes_value = spec
                if not takes_value:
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
                elif lname == "--method":
                    api_method = val.lower()
                elif lname == "--raw-field":
                    saw_raw_field = True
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
        if q_idx >= 0:
            ep = ep[:q_idx]
        h_idx = ep.find("#")
        if h_idx >= 0:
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
            if not _is_valid_gh_ident(ep_parts[1]) or not _is_valid_gh_ident(ep_parts[2]):
                return {"allowed": False, "reason": "SEC-02 REFUSED: invalid repos/ target in gh api"}
            if target_owner and (target_owner != ep_parts[1] or target_repo != ep_parts[2]):
                return {"allowed": False, "reason": "SEC-02 REFUSED: conflicting repo targets"}
            target_owner, target_repo = ep_parts[1], ep_parts[2]
            rest = "/".join(ep_parts[3:])
            if writes:
                for br in PROTECTED_BRANCHES:
                    if rest == "git/refs/heads/" + br or rest.startswith("git/refs/heads/" + br + "/") or rest == "branches/" + br or rest.startswith("branches/" + br + "/"):
                        return {"allowed": False, "reason": "SEC-02 REFUSED: mutating protected ref '" + br + "' via gh api is blocked"}
        elif ep_parts[0] == "orgs" and len(ep_parts) >= 2 and not writes:
            if not _is_valid_gh_ident(ep_parts[1]):
                return {"allowed": False, "reason": "SEC-02 REFUSED: invalid orgs/ target in gh api"}
            target_owner = ep_parts[1]
            target_repo = "*"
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
        elif cmd == "repo" and sub == "list" and len(positionals) >= 3:
            org_pos = positionals[2].strip().lower()
            if "%" in org_pos or not _is_valid_gh_ident(org_pos):
                return {"allowed": False, "reason": "SEC-02 REFUSED: invalid positional org '" + positionals[2] + "'"}
            target_owner = org_pos
            target_repo = "*"

    if target_owner == "mas-bandwidth" and (owner != "glenn" or domain != "mas-bandwidth"):
        return {"allowed": False, "reason": "SEC-02 REFUSED: mas-bandwidth target requires owner glenn in mas-bandwidth domain"}

    grants = context.get("grants", {})
    grants_repos = context.get("repos", grants.get("repos", None) if type(grants) == "dict" else None)
    if grants_repos != None:
        if not target_owner or not target_repo:
            return {"allowed": False, "reason": "GH REFUSED: explicit owner/repo target required when repo grants are active"}
        ok_grant, grant_reason = _check_repo_grant(grants_repos, target_owner, target_repo, writes)
        if not ok_grant:
            return {"allowed": False, "reason": grant_reason}

    if cmd == "pr" and sub == "merge" and is_child:
        return {"allowed": False, "reason": "GH REFUSED: child subagent cannot merge PRs directly"}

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
        },
    }
    if decide_ssh_call({"ai": "", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "space"}, fleet)["allowed"]:
        fail("empty ai must be refused")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "space", "action": "exec_raw"}, fleet)["allowed"]:
        fail("unknown ssh action must be refused")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "studio.tail.ts.net"}, fleet)["allowed"]:
        fail("self ssh must be refused")
    r_space = decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "Space."}, fleet)
    if not r_space["allowed"] or r_space["user"] != "glenn":
        fail("glenn+mas should reach space using configured login user, not ai name")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "host": "nouser"}, fleet)["allowed"]:
        fail("host with no configured ssh login user must refuse instead of using ai name")
    r_id_user = decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "host": "nouser", "user": "buildbot", "hosts": ["nouser", "vision"]}, fleet)
    if not r_id_user["allowed"] or r_id_user["user"] != "buildbot":
        fail("explicit identity user + matching hosts grant must succeed")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "host": "vision", "hosts": ["space"]}, fleet)["allowed"]:
        fail("host outside per-AI hosts grant must be refused")
    if decide_ssh_call({"ai": "emma", "owner": "patrick", "workspace_org": "mas-bandwidth", "host": "space"}, fleet)["allowed"]:
        fail("non-owner must be refused mas host")

    # Strict allowlist & bypass regressions (matching app/broker/policy.cpp)
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["auth", "token"]})["allowed"]:
        fail("gh auth must fail SEC-02")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("robot domain cannot reach mas-bandwidth repo")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "-Rmas-bandwidth/nexus"]})["allowed"]:
        fail("attached -Rmas-bandwidth must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "--repo=https://github.com/mas-bandwidth/nexus"]})["allowed"]:
        fail("URL repo mas-bandwidth must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["repo", "view", "mas-bandwidth/nexus"]})["allowed"]:
        fail("positional mas-bandwidth repo must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "repos/mas-bandwidth/nexus/pulls"]})["allowed"]:
        fail("gh api repos/mas-bandwidth must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["api", "repos/mas-bandwidth/nexus/pulls", "-qenv.GH_TOKEN"]})["allowed"]:
        fail("attached -qenv must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["api", "repos/mas-bandwidth/nexus/pulls", "-Fbody=@/etc/passwd"]})["allowed"]:
        fail("attached -F file flag must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["pr", "list", "--hostname", "evil.example"]})["allowed"]:
        fail("--hostname override must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["api", "repos/mas-bandwidth/nexus/pulls", "-H", "Authorization: token x"]})["allowed"]:
        fail("Authorization header override must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["api", "repos/mas-bandwidth/nexus/pulls", "-HAuthorization: token x"]})["allowed"]:
        fail("attached -HAuthorization override must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["api", "graphql", "-f", "query={viewer{login}}"]})["allowed"]:
        fail("gh api graphql must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["search", "repos", "--owner=mas-bandwidth"]})["allowed"]:
        fail("gh search repos --owner= must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "repos/mas%2dbandwidth/nexus/pulls"]})["allowed"]:
        fail("percent-encoded org in api path must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "list", "--repo", "mas%2dbandwidth/nexus"]})["allowed"]:
        fail("percent-encoded org in --repo must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["release", "upload", "v1.0.0", "/etc/passwd", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("gh release upload of arbitrary files must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "-X", "DELETE", "repos/robotgamedevelopers/nexus/issues/1"]})["allowed"]:
        fail("gh api -X DELETE must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "-X", "PATCH", "repos/robotgamedevelopers/nexus/git/refs/heads/v2"]})["allowed"]:
        fail("gh api -X PATCH on protected ref v2 must be refused")

    # Per-AI repo grants (read vs write, exact owner/repo matching)
    ro_grants = {"repos": {"robotgamedevelopers/nexus": "read"}}
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": ro_grants, "args": ["pr", "view", "1", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("read grant should allow pr view")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": ro_grants, "args": ["pr", "comment", "1", "--body", "hi", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("read-only grant must refuse mutating pr comment")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": ro_grants, "args": ["pr", "view", "1", "--repo", "robotgamedevelopers/other"]})["allowed"]:
        fail("ungranted repo must be refused")
    rw_grants = {"repos": {"robotgamedevelopers/nexus": "write"}}
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "grants": rw_grants, "args": ["pr", "comment", "1", "--body", "hi", "--repo", "robotgamedevelopers/nexus"]})["allowed"]:
        fail("write grant should allow pr comment")

    if not decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["pr", "checks", "1", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("glenn+mas pr checks should succeed")
    if decide_git_push({"branch": "main", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("non-admin direct push to main must refuse")
    if decide_git_push({"branch": "emma/feat", "force": True, "is_admin": True, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("force push must refuse")
    if not decide_git_push({"branch": "emma/feat", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("clean branch push should succeed")
