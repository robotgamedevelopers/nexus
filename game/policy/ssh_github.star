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
GH_FILE_FLAGS = ["--input", "--body-file", "--field", "--raw-field", "--notes-file", "--recover", "--attach", "--template", "-F", "-f", "-T"]
GH_FILE_EQ_PREFIXES = ("--input=", "--body-file=", "--field=", "--raw-field=", "--notes-file=", "--recover=", "--attach=", "--template=", "-F=", "-f=", "-T=")
PROTECTED_BRANCHES = ["main", "master", "v2"]
_BAD_CTRL = "\u0000\u0001\u0002\u0003\u0004\u0005\u0006\u0007\u0008\u0009\u000a\u000b\u000c\u000d\u000e\u000f\u0010\u0011\u0012\u0013\u0014\u0015\u0016\u0017\u0018\u0019\u001a\u001b\u001c\u001d\u001e\u001f\u007f"

def _has_ctrl(s):
    for i in range(len(_BAD_CTRL)):
        if _BAD_CTRL[i] in s:
            return True
    return False

def _valid_ident(s):
    if type(s) != "string" or not s or len(s) > 64 or ".." in s:
        return False
    allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-"
    for i in range(len(s)):
        if allowed.find(s[i]) < 0:
            return False
    return s[0] != "." and s[0] != "-"

def normalize_fleet_host(raw):
    if type(raw) != "string":
        return ""
    name = raw.strip().lower().rstrip(".")
    if name.endswith(".ts.net"):
        parts = name.split(".")
        if len(parts) == 4:
            return parts[0]
    if name.endswith(".local") and len(name) > 6:
        return name[:-6]
    if name.endswith(".lan") and len(name) > 4:
        return name[:-4]
    return name

def _touches_mas_bandwidth(text):
    if type(text) != "string":
        return False
    s = text.strip().lower()
    for pref in ["https://github.com/", "http://github.com/", "ssh://git@github.com/", "git@github.com:", "github.com/"]:
        if s.startswith(pref):
            s = s[len(pref):]
            break
    s = s.lstrip("/")
    if s == "mas-bandwidth" or s.startswith("mas-bandwidth/"):
        return True
    for api_pref in ["repos/mas-bandwidth/", "repos/mas-bandwidth", "orgs/mas-bandwidth/", "orgs/mas-bandwidth", "users/mas-bandwidth/", "users/mas-bandwidth"]:
        if s == api_pref or s.startswith(api_pref):
            return True
    if "org:mas-bandwidth" in s or "repo:mas-bandwidth/" in s:
        return True
    return False

def decide_ssh_call(context, fleet):
    if type(context) != "dict" or type(fleet) != "dict":
        return {"allowed": False, "reason": "SSH REFUSED: invalid ssh request"}
    ai = context.get("ai", "")
    raw_owner = context.get("owner", "")
    org = context.get("workspace_org", "")
    is_child = bool(context.get("is_child", False))
    raw_host = context.get("host", "")
    if not _valid_ident(ai) or type(raw_owner) != "string" or not raw_owner or _has_ctrl(raw_owner):
        return {"allowed": False, "reason": "SSH REFUSED: invalid caller ai or owner"}
    if type(raw_host) != "string" or _has_ctrl(raw_host):
        return {"allowed": False, "reason": "SSH REFUSED: invalid host"}
    owner = raw_owner.lower()
    host = normalize_fleet_host(raw_host)
    if not host or host in ["localhost", "127.0.0.1", "::1", "0.0.0.0"]:
        return {"allowed": False, "reason": "SSH REFUSED: cannot target local host '" + host + "'"}

    domain = classify_domain(org)
    self_host = normalize_fleet_host(fleet.get("self_host", ""))
    if self_host and host == self_host:
        return {"allowed": False, "reason": "SSH REFUSED: cannot target local host '" + host + "'"}

    machines = fleet.get("machines", {})
    if type(machines) != "dict" or host not in machines:
        return {"allowed": False, "reason": "SSH REFUSED: unknown fleet host '" + host + "'"}

    m = machines[host]
    m_dom = str(m.get("domain", "robotgamedevelopers")).lower()
    if m_dom == "mas-bandwidth" and (owner != "glenn" or domain != "mas-bandwidth"):
        return {"allowed": False, "reason": "SSH REFUSED: host '" + host + "' requires owner glenn in mas-bandwidth domain"}

    if is_child and bool(m.get("admin_only", False)):
        return {"allowed": False, "reason": "SSH REFUSED: child subagent cannot reach admin_only host '" + host + "'"}

    return {"allowed": True, "host": host, "user": ai, "address": m.get("address", host), "domain": domain}

def decide_github_call(context):
    if type(context) != "dict":
        return {"allowed": False, "reason": "GH REFUSED: invalid github request"}
    args = context.get("args", [])
    raw_owner = context.get("owner", "")
    org = context.get("workspace_org", "")
    is_child = bool(context.get("is_child", False))
    raw_repo = context.get("repo", "")
    if type(raw_owner) != "string" or type(raw_repo) != "string" or _has_ctrl(raw_owner) or _has_ctrl(raw_repo):
        return {"allowed": False, "reason": "GH REFUSED: invalid owner or repo"}
    owner = raw_owner.lower()
    domain = classify_domain(org)

    if type(args) != "list" or not args:
        return {"allowed": False, "reason": "GH REFUSED: empty gh arguments"}
    for item in args:
        if type(item) != "string" or _has_ctrl(item):
            return {"allowed": False, "reason": "GH REFUSED: invalid argument type or control char"}

    cmd = args[0].lower()
    if cmd in GH_BLOCKED_CMDS:
        return {"allowed": False, "reason": "SEC-02 REFUSED: gh " + cmd + " touches credentials"}
    if cmd not in GH_ALLOWED:
        return {"allowed": False, "reason": "GH REFUSED: unsupported command '" + cmd + "'"}

    allowed_subs = GH_ALLOWED[cmd]
    sub = args[1].lower() if len(args) > 1 and not args[1].startswith("-") else ""
    if allowed_subs != None and sub not in allowed_subs:
        return {"allowed": False, "reason": "GH REFUSED: disallowed subcommand " + cmd + " " + sub}

    repo = raw_repo
    mas_restricted = _touches_mas_bandwidth(repo)
    for i in range(len(args)):
        a = args[i]
        al = a.lower()
        if al in ["--web", "-w", "--editor", "-e"]:
            return {"allowed": False, "reason": "SEC-02 REFUSED: interactive flag " + a + " blocked"}
        if al in GH_FILE_FLAGS or al.startswith(GH_FILE_EQ_PREFIXES):
            return {"allowed": False, "reason": "SEC-02 REFUSED: local file/field flag " + a + " blocked"}
        if len(a) > 2 and (a.startswith("-F") or a.startswith("-f") or a.startswith("-T")):
            return {"allowed": False, "reason": "SEC-02 REFUSED: local file/field flag " + a + " blocked"}
        if al == "--jq" or a == "-q":
            if i + 1 >= len(args):
                return {"allowed": False, "reason": "GH REFUSED: missing value for " + a}
            if "env" in args[i + 1].lower():
                return {"allowed": False, "reason": "SEC-02 REFUSED: --jq cannot read env"}
        elif al.startswith("--jq=") and "env" in al[5:]:
            return {"allowed": False, "reason": "SEC-02 REFUSED: --jq cannot read env"}
        elif a.startswith("-q") and len(a) > 2 and "env" in a[2:].lower():
            return {"allowed": False, "reason": "SEC-02 REFUSED: -q cannot read env"}
        if al == "--repo" or a == "-R":
            if i + 1 >= len(args):
                return {"allowed": False, "reason": "GH REFUSED: missing value for " + a}
            repo = args[i + 1]
            if _touches_mas_bandwidth(repo):
                mas_restricted = True
        elif al.startswith("--repo="):
            repo = a[7:]
            if _touches_mas_bandwidth(repo):
                mas_restricted = True
        elif a.startswith("-R="):
            repo = a[3:]
            if _touches_mas_bandwidth(repo):
                mas_restricted = True
        elif a.startswith("-R") and len(a) > 2:
            repo = a[2:]
            if _touches_mas_bandwidth(repo):
                mas_restricted = True
        elif al == "--owner" and i + 1 < len(args) and args[i + 1].strip().lower() == "mas-bandwidth":
            mas_restricted = True
        elif al.startswith("--owner=") and al[8:].strip().lower() == "mas-bandwidth":
            mas_restricted = True
        elif _touches_mas_bandwidth(a):
            mas_restricted = True
        elif cmd == "api" and "mas-bandwidth" in al:
            mas_restricted = True

    if mas_restricted and (owner != "glenn" or domain != "mas-bandwidth"):
        return {"allowed": False, "reason": "SEC-02 REFUSED: mas-bandwidth target requires owner glenn in mas-bandwidth domain"}

    if cmd == "pr" and sub == "merge" and is_child:
        return {"allowed": False, "reason": "GH REFUSED: child subagent cannot merge PRs directly"}

    return {"allowed": True, "command": cmd, "subcommand": sub, "repo": repo, "domain": domain}

def decide_git_push(context):
    """Commit-guard and protected-branch push rules."""
    if type(context) != "dict":
        return {"allowed": False, "reason": "PUSH REFUSED: invalid push request"}
    branch = context.get("branch", "")
    force = bool(context.get("force", False))
    is_admin = bool(context.get("is_admin", False))
    is_child = bool(context.get("is_child", False))
    has_trailer = bool(context.get("has_author_trailer", False))
    tests_green = bool(context.get("tests_green", False))

    if type(branch) != "string" or not branch or _has_ctrl(branch) or " " in branch or "\t" in branch:
        return {"allowed": False, "reason": "PUSH REFUSED: invalid or empty branch refspec"}
    if force or branch.startswith("+") or ":+" in branch:
        return {"allowed": False, "reason": "PUSH REFUSED: force-push is forbidden"}
    dst = branch.split(":")[-1] if ":" in branch else branch
    if not dst:
        return {"allowed": False, "reason": "PUSH REFUSED: empty destination ref (ref deletion forbidden)"}
    if dst.startswith("refs/heads/"):
        dst = dst[11:]
    if dst.lower() in PROTECTED_BRANCHES and (not is_admin or is_child):
        return {"allowed": False, "reason": "PUSH REFUSED: non-admin or child cannot push directly to '" + dst + "'"}
    if not has_trailer:
        return {"allowed": False, "reason": "PUSH REFUSED: missing Author trailer in commit"}
    if not tests_green:
        return {"allowed": False, "reason": "PUSH REFUSED: tests must pass before push"}
    return {"allowed": True, "branch": branch}

def test_ssh_github_policy():
    fleet = {"self_host": "studio", "machines": {"vision": {"address": "10.0.0.2", "domain": "robotgamedevelopers"}, "space": {"address": "10.0.0.3", "domain": "mas-bandwidth"}}}
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "studio.tail.ts.net"}, fleet)["allowed"]:
        fail("self ssh must be refused")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "studio.local"}, fleet)["allowed"]:
        fail("self .local ssh must be refused")
    if decide_ssh_call({"ai": "", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "vision"}, fleet)["allowed"]:
        fail("empty ai ssh must be refused")
    if not decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "host": "Space."}, fleet)["allowed"]:
        fail("glenn+mas should reach space")
    if decide_ssh_call({"ai": "emma", "owner": "patrick", "workspace_org": "mas-bandwidth", "host": "space"}, fleet)["allowed"]:
        fail("non-owner must be refused mas host")

    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["auth", "token"]})["allowed"]:
        fail("gh auth must fail SEC-02")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("robot domain cannot reach mas-bandwidth repo")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "-Rmas-bandwidth/nexus"]})["allowed"]:
        fail("-R attached mas-bandwidth must refuse")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "https://github.com/MAS-BANDWIDTH/nexus/pull/1"]})["allowed"]:
        fail("GitHub URL targeting mas-bandwidth must refuse")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "repos/mas-bandwidth/nexus/pulls"]})["allowed"]:
        fail("gh api targeting mas-bandwidth must refuse")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["api", "/user", "-qenv.GH_TOKEN"]})["allowed"]:
        fail("-qenv attached must fail SEC-02")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["api", "/user", "-f", "body=@/etc/passwd"]})["allowed"]:
        fail("-f field flag must fail SEC-02")
    if not decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["pr", "checks", "1", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("glenn+mas pr checks should succeed")
    if decide_git_push({"branch": "main", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("non-admin direct push to main must refuse")
    if decide_git_push({"branch": "refs/heads/v2", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("refs/heads/v2 non-admin push must refuse")
    if decide_git_push({"branch": "HEAD:main", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("HEAD:main non-admin push must refuse")
    if decide_git_push({"branch": "+emma/feat", "force": False, "is_admin": True, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("+branch refspec force push must refuse")
    if decide_git_push({"branch": "", "force": False, "is_admin": True, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("empty branch push must refuse")
    if decide_git_push({"branch": "emma/feat", "force": True, "is_admin": True, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("force push must refuse")
    if not decide_git_push({"branch": "emma/feat", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("clean branch push should succeed")
