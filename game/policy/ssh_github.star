"""Game Layer S2: fleet SSH host/login policy + GitHub verb, org, SEC-02, and protected-branch guards."""

load("policy/credentials.star", "classify_domain")

GH_ALLOWED = {
    "pr": ["checks", "close", "comment", "create", "diff", "edit", "list", "lock", "merge", "ready", "reopen", "review", "status", "view"],
    "issue": ["close", "comment", "create", "edit", "list", "reopen", "status", "view"],
    "run": ["cancel", "list", "rerun", "view", "watch"],
    "workflow": ["list", "run", "view"],
    "repo": ["list", "view"],
    "release": ["create", "edit", "list", "upload", "verify", "view"],
    "search": ["code", "commits", "issues", "prs", "repos"],
    "status": None,
    "api": None,
}

GH_BLOCKED_CMDS = ["auth", "config", "secret", "variable", "ssh-key", "gpg-key", "codespace", "extension", "extensions", "ext", "alias", "gist"]
GH_FILE_FLAGS = ["--input", "--body-file", "--field", "--notes-file", "--recover", "--attach", "-F", "-T"]
GH_FILE_PREFIXES = ["--input=", "--body-file=", "--field=", "--notes-file=", "--recover=", "--attach="]
SSH_ALLOWED_ACTIONS = ["run", "copy_to", "copy_from"]
PROTECTED_BRANCHES = ["main", "master", "v2"]

def normalize_fleet_host(raw):
    name = raw.lower().rstrip(".")
    if name.endswith(".ts.net"):
        parts = name.split(".")
        if len(parts) == 4:
            return parts[0]
    return name

def _extract_org_from_repo_or_url(raw):
    s = raw.strip().lower()
    if s.startswith("https://github.com/"):
        s = s[len("https://github.com/"):]
    elif s.startswith("http://github.com/"):
        s = s[len("http://github.com/"):]
    elif s.startswith("github.com/"):
        s = s[len("github.com/"):]
    if s.startswith("repos/"):
        s = s[len("repos/"):]
    elif s.startswith("/repos/"):
        s = s[len("/repos/"):]
    elif s.startswith("orgs/"):
        s = s[len("orgs/"):]
    elif s.startswith("/orgs/"):
        s = s[len("/orgs/"):]
    parts = s.split("/")
    if len(parts) >= 1:
        return parts[0]
    return ""

def _touches_mas_org(raw):
    s = raw.lower()
    if _extract_org_from_repo_or_url(s) == "mas-bandwidth":
        return True
    if "mas-bandwidth/" in s or "/mas-bandwidth" in s:
        return True
    return False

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

    m = machines[host]
    m_dom = m.get("domain", "robotgamedevelopers")
    if m_dom == "mas-bandwidth" and (owner != "glenn" or domain != "mas-bandwidth"):
        return {"allowed": False, "reason": "SSH REFUSED: host '" + host + "' requires owner glenn in mas-bandwidth domain"}
    if is_child and bool(m.get("admin_only", False)):
        return {"allowed": False, "reason": "SSH REFUSED: child subagent cannot reach admin_only host '" + host + "'"}

    return {"allowed": True, "host": host, "user": ai, "address": m.get("address", host), "domain": domain}

def decide_github_call(context):
    args = context.get("args", [])
    owner = context.get("owner", "").lower()
    org = context.get("workspace_org", "")
    is_admin = bool(context.get("is_admin", False))
    is_child = bool(context.get("is_child", False))
    domain = classify_domain(org)

    if not args:
        return {"allowed": False, "reason": "GH REFUSED: empty gh arguments"}
    cmd = args[0].lower()
    if cmd in GH_BLOCKED_CMDS:
        return {"allowed": False, "reason": "SEC-02 REFUSED: gh " + cmd + " touches credentials"}
    if cmd not in GH_ALLOWED:
        return {"allowed": False, "reason": "GH REFUSED: unsupported command '" + cmd + "'"}

    allowed_subs = GH_ALLOWED[cmd]
    sub = args[1].lower() if len(args) > 1 and not args[1].startswith("-") else ""
    if allowed_subs != None and sub not in allowed_subs:
        return {"allowed": False, "reason": "GH REFUSED: disallowed subcommand " + cmd + " " + sub}

    repo = context.get("repo", "")
    touched_mas = _touches_mas_org(repo)

    for i in range(len(args)):
        a = args[i]
        al = a.lower()
        if al in ["--web", "-w", "--editor", "-e"]:
            return {"allowed": False, "reason": "SEC-02 REFUSED: interactive flag " + a + " blocked"}
        if al == "--hostname" or al.startswith("--hostname="):
            return {"allowed": False, "reason": "SEC-02 REFUSED: --hostname override blocked"}
        if al in GH_FILE_FLAGS:
            return {"allowed": False, "reason": "SEC-02 REFUSED: local file flag " + a + " blocked"}
        for pfx in GH_FILE_PREFIXES:
            if al.startswith(pfx):
                return {"allowed": False, "reason": "SEC-02 REFUSED: local file flag " + a + " blocked"}
        if (a.startswith("-F") and len(a) > 2) or (a.startswith("-T") and len(a) > 2):
            return {"allowed": False, "reason": "SEC-02 REFUSED: attached local file flag " + a + " blocked"}
        if (al == "-h" or al == "--header") and i + 1 < len(args) and "authorization" in args[i + 1].lower():
            return {"allowed": False, "reason": "SEC-02 REFUSED: Authorization header override blocked"}
        if al.startswith("--header=") and "authorization" in al:
            return {"allowed": False, "reason": "SEC-02 REFUSED: Authorization header override blocked"}
        if (al == "--jq" or a == "-q") and i + 1 < len(args) and "env" in args[i + 1].lower():
            return {"allowed": False, "reason": "SEC-02 REFUSED: --jq cannot read env"}
        if al.startswith("--jq=") and "env" in al:
            return {"allowed": False, "reason": "SEC-02 REFUSED: --jq cannot read env"}
        if a.startswith("-q") and len(a) > 2 and "env" in al[2:]:
            return {"allowed": False, "reason": "SEC-02 REFUSED: -q cannot read env"}
        if (al == "--template" or a == "-t") and i + 1 < len(args) and "env" in args[i + 1].lower():
            return {"allowed": False, "reason": "SEC-02 REFUSED: --template cannot read env"}
        if al.startswith("--template=") and "env" in al:
            return {"allowed": False, "reason": "SEC-02 REFUSED: --template cannot read env"}
        if (al == "--repo" or a == "-R") and i + 1 < len(args):
            repo = args[i + 1]
            if _touches_mas_org(repo):
                touched_mas = True
        elif al.startswith("--repo="):
            repo = a[7:]
            if _touches_mas_org(repo):
                touched_mas = True
        elif a.startswith("-R") and len(a) > 2:
            repo = a[3:] if a.startswith("-R=") else a[2:]
            if _touches_mas_org(repo):
                touched_mas = True
        elif i >= 1 and _touches_mas_org(a):
            touched_mas = True

    if touched_mas and (owner != "glenn" or domain != "mas-bandwidth"):
        return {"allowed": False, "reason": "SEC-02 REFUSED: mas-bandwidth target requires owner glenn in mas-bandwidth domain"}

    if cmd == "pr" and sub == "merge" and is_child:
        return {"allowed": False, "reason": "GH REFUSED: child subagent cannot merge PRs directly"}

    return {"allowed": True, "command": cmd, "subcommand": sub, "repo": repo, "domain": domain}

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
    fleet = {"self_host": "studio", "machines": {"vision": {"address": "10.0.0.2", "domain": "robotgamedevelopers"}, "space": {"address": "10.0.0.3", "domain": "mas-bandwidth"}}}
    if decide_ssh_call({"ai": "", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "space"}, fleet)["allowed"]:
        fail("empty ai must be refused")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "space", "action": "exec_raw"}, fleet)["allowed"]:
        fail("unknown ssh action must be refused")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "studio.tail.ts.net"}, fleet)["allowed"]:
        fail("self ssh must be refused")
    if not decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "Space."}, fleet)["allowed"]:
        fail("glenn+mas should reach space")
    if decide_ssh_call({"ai": "emma", "owner": "patrick", "workspace_org": "mas-bandwidth", "host": "space"}, fleet)["allowed"]:
        fail("non-owner must be refused mas host")

    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["auth", "token"]})["allowed"]:
        fail("gh auth must fail SEC-02")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("robot domain cannot reach mas-bandwidth repo")
    # H10/H23 SEC-02 bypass checks: attached -R, URL form, positional repo, gh api path, attached -q/-F, --hostname, Authorization header
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "-Rmas-bandwidth/nexus"]})["allowed"]:
        fail("attached -Rmas-bandwidth must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "--repo=https://github.com/mas-bandwidth/nexus"]})["allowed"]:
        fail("URL repo mas-bandwidth must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["repo", "view", "mas-bandwidth/nexus"]})["allowed"]:
        fail("positional mas-bandwidth repo must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "repos/mas-bandwidth/nexus/pulls"]})["allowed"]:
        fail("gh api repos/mas-bandwidth must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["api", "user", "-qenv.GH_TOKEN"]})["allowed"]:
        fail("attached -qenv must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["api", "user", "-Fbody=@/etc/passwd"]})["allowed"]:
        fail("attached -F file flag must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["pr", "list", "--hostname", "evil.example"]})["allowed"]:
        fail("--hostname override must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["api", "user", "-H", "Authorization: token x"]})["allowed"]:
        fail("Authorization header override must be refused")
    if not decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["pr", "checks", "1", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("glenn+mas pr checks should succeed")
    if decide_git_push({"branch": "main", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("non-admin direct push to main must refuse")
    if decide_git_push({"branch": "emma/feat", "force": True, "is_admin": True, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("force push must refuse")
    if not decide_git_push({"branch": "emma/feat", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("clean branch push should succeed")
