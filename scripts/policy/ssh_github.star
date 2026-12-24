"""Scripting Layer S2: fleet SSH host/login policy + GitHub verb, org, SEC-02, and protected-branch guards."""

load("policy/credentials.star", "classify_domain", "holds_mas")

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
PROTECTED_BRANCHES = ["main", "master", "v2"]

def normalize_fleet_host(raw):
    name = raw.lower().rstrip(".")
    if name.endswith(".ts.net"):
        parts = name.split(".")
        if len(parts) == 4:
            return parts[0]
    return name

# v1.0.80 policy/ai_login.py: the fleet machines a non-admin AI has no shell login on (row 1.12). AI_LOGINS_NEVER is
# nova-fleet ai-logins' default (crash, uptime) plus the managed hosts with no non-admin AI shell; crash is the
# crash-report store, service-only. On a WSL guest (AI_LOGINS_SUDO_ONLY) a login is root-equivalent, so only the admin
# AI has one. A Darwin machine's post-quantum login is not provisioned yet, and the person's key is not a fallback.
AI_LOGINS_NEVER = ["crash", "uptime", "git-mas", "git-robot", "web", "mail"]
AI_LOGINS_SUDO_ONLY = ["captain", "captain-ci"]

def ai_shell_login_refusal(name, os_name):
    """Why a non-admin AI has no shell login on the fleet machine `name` (its registry os `os_name`), or ""."""
    n = name.lower().rstrip(".")
    if n in AI_LOGINS_NEVER:
        return name + " has no AI shell login."
    if n in AI_LOGINS_SUDO_ONLY:
        return name + " takes only the admin AI's login."
    if os_name.lower() == "darwin":
        return name + " is not on a post-quantum login yet."
    return ""

def decide_ssh_call(context, fleet):
    ai = context.get("ai", "")
    owner = context.get("owner", "").lower()
    org = context.get("workspace_org", "")
    is_child = bool(context.get("is_child", False))
    host = normalize_fleet_host(context.get("host", ""))
    action = context.get("action", "run")

    domain = classify_domain(org)
    self_host = normalize_fleet_host(fleet.get("self_host", ""))
    if self_host and host == self_host:
        return {"allowed": False, "reason": "SSH REFUSED: cannot target local host '" + host + "'"}

    machines = fleet.get("machines", {})
    if host not in machines:
        return {"allowed": False, "reason": "SSH REFUSED: unknown fleet host '" + host + "'"}

    m = machines[host]
    m_dom = m.get("domain", "robotgamedevelopers")
    if m_dom == "mas-bandwidth" and not holds_mas(owner, context.get("mas_owner", ""), domain):
        return {"allowed": False, "reason": "SSH REFUSED: host '" + host + "' requires the mas-bandwidth owner in mas-bandwidth domain"}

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
    for i in range(len(args)):
        a = args[i]
        al = a.lower()
        if al in ["--web", "-w", "--editor", "-e"]:
            return {"allowed": False, "reason": "SEC-02 REFUSED: interactive flag " + a + " blocked"}
        if al in GH_FILE_FLAGS or al.startswith("--input=") or al.startswith("--body-file=") or al.startswith("--field="):
            return {"allowed": False, "reason": "SEC-02 REFUSED: local file flag " + a + " blocked"}
        if (al == "--jq" or a == "-q") and i + 1 < len(args) and "env" in args[i + 1].lower():
            return {"allowed": False, "reason": "SEC-02 REFUSED: --jq cannot read env"}
        if al.startswith("--jq=") and "env" in al:
            return {"allowed": False, "reason": "SEC-02 REFUSED: --jq cannot read env"}
        if (al == "--repo" or a == "-R") and i + 1 < len(args):
            repo = args[i + 1]
        elif al.startswith("--repo="):
            repo = a[7:]

    if repo.lower().startswith("mas-bandwidth/") and not holds_mas(owner, context.get("mas_owner", ""), domain):
        return {"allowed": False, "reason": "SEC-02 REFUSED: repo '" + repo + "' requires the mas-bandwidth owner in mas-bandwidth domain"}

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
    if ai_shell_login_refusal("crash", "") != "crash has no AI shell login.":
        fail("crash has no AI login")
    if ai_shell_login_refusal("Git-Robot.", "linux") != "Git-Robot. has no AI shell login.":
        fail("a service machine is matched without case and trailing dot")
    for m in ["uptime", "git-mas", "web", "mail"]:
        if ai_shell_login_refusal(m, "") == "":
            fail(m + " has no AI login")
    if ai_shell_login_refusal("captain-ci", "linux") != "captain-ci takes only the admin AI's login.":
        fail("captain-ci is admin only")
    if ai_shell_login_refusal("captain", "") != "captain takes only the admin AI's login.":
        fail("captain is admin only")
    if ai_shell_login_refusal("macmini", "DARWIN") != "macmini is not on a post-quantum login yet.":
        fail("a Darwin machine has no PQ login yet")
    if ai_shell_login_refusal("bench1", "linux") != "":
        fail("a Linux machine takes the AI's login")
    if ai_shell_login_refusal("crashy", "") != "":
        fail("only the named machines are refused")
    fleet = {"self_host": "studio", "machines": {"vision": {"address": "10.0.0.2", "domain": "robotgamedevelopers"}, "space": {"address": "10.0.0.3", "domain": "mas-bandwidth"}}}
    if decide_ssh_call({"ai": "emma", "owner": "quill", "mas_owner": "quill", "workspace_org": "mas-bandwidth", "host": "studio.tail.ts.net"}, fleet)["allowed"]:
        fail("self ssh must be refused")
    if not decide_ssh_call({"ai": "emma", "owner": "quill", "mas_owner": "quill", "workspace_org": "mas-bandwidth", "host": "Space."}, fleet)["allowed"]:
        fail("the mas owner in mas should reach space")
    if decide_ssh_call({"ai": "emma", "owner": "harbor", "mas_owner": "quill", "workspace_org": "mas-bandwidth", "host": "space"}, fleet)["allowed"]:
        fail("non-owner must be refused mas host")
    if decide_ssh_call({"ai": "emma", "owner": "quill", "workspace_org": "mas-bandwidth", "host": "space"}, fleet)["allowed"]:
        fail("no mas_owner configured: nobody reaches a mas host")
    if decide_github_call({"owner": "quill", "workspace_org": "mas-bandwidth", "args": ["pr", "view", "1", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("no mas_owner configured: nobody reaches a mas repo")

    if decide_github_call({"owner": "quill", "mas_owner": "quill", "workspace_org": "mas-bandwidth", "args": ["auth", "token"]})["allowed"]:
        fail("gh auth must fail SEC-02")
    if decide_github_call({"owner": "quill", "mas_owner": "quill", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("robot domain cannot reach mas-bandwidth repo")
    if not decide_github_call({"owner": "quill", "mas_owner": "quill", "workspace_org": "mas-bandwidth", "args": ["pr", "checks", "1", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("the mas owner in mas pr checks should succeed")
    if decide_git_push({"branch": "main", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("non-admin direct push to main must refuse")
    if decide_git_push({"branch": "emma/feat", "force": True, "is_admin": True, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("force push must refuse")
    if not decide_git_push({"branch": "emma/feat", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("clean branch push should succeed")
