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
GH_LONG_FILE_FLAGS = ["--input", "--body-file", "--field", "--notes-file", "--recover", "--attach", "--raw-field"]
GH_API_BLOCKED_METHODS = ["DELETE", "PUT", "PATCH"]
PROTECTED_BRANCHES = ["main", "master", "v2"]

def normalize_fleet_host(raw):
    name = raw.lower().rstrip(".")
    if name.endswith(".ts.net"):
        parts = name.split(".")
        if len(parts) == 4:
            return parts[0]
    return name

def _extract_repo_from_token(tok):
    """Extract an owner/name repo reference from a flag value, URL, repos/... API path, or owner/name token."""
    t = tok.strip()
    if not t:
        return ""
    tl = t.lower()
    # Strip leading slashes for API paths like /repos/owner/name/...
    api_t = t.lstrip("/")
    api_tl = api_t.lower()
    if api_tl.startswith("repos/"):
        parts = api_t.split("/")
        if len(parts) >= 3 and parts[1] and parts[2]:
            return parts[1] + "/" + parts[2]
        return ""
    # GitHub URLs: https://github.com/owner/name/... or github.com/owner/name
    idx = tl.find("github.com/")
    if idx >= 0:
        rest = t[idx + 11:]
        parts = rest.split("/")
        if len(parts) >= 2 and parts[0] and parts[1]:
            name = parts[1]
            if name.endswith(".git"):
                name = name[:-4]
            return parts[0] + "/" + name
    # Plain owner/name (exactly one slash, no leading dash, no scheme)
    if not t.startswith("-") and "://" not in t and t.count("/") == 1:
        parts = t.split("/")
        if parts[0] and parts[1] and "." not in parts[0]:
            return parts[0] + "/" + parts[1]
    return ""

def decide_ssh_call(context, fleet):
    ai = context.get("ai", "")
    owner = context.get("owner", "").lower()
    org = context.get("workspace_org", "")
    is_admin = bool(context.get("is_admin", False))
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
    if m_dom == "mas-bandwidth" and (owner != "glenn" or domain != "mas-bandwidth"):
        return {"allowed": False, "reason": "SSH REFUSED: host '" + host + "' requires owner glenn in mas-bandwidth domain"}

    if bool(m.get("admin_only", False)) and (not is_admin or is_child):
        return {"allowed": False, "reason": "SSH REFUSED: host '" + host + "' is admin_only"}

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
    repos_seen = []
    if repo:
        repos_seen.append(repo)

    api_method = "GET"
    api_endpoints = []
    release_upload_positionals = 0
    skip_next = False

    for i in range(len(args)):
        a = args[i]
        al = a.lower()
        if skip_next:
            skip_next = False
            continue

        if al in ["--web", "-w", "--editor", "-e"]:
            return {"allowed": False, "reason": "SEC-02 REFUSED: interactive flag " + a + " blocked"}

        # Block local file flags (exact, --flag=..., and attached -F... / -T...)
        for ff in GH_LONG_FILE_FLAGS:
            if al == ff or al.startswith(ff + "="):
                return {"allowed": False, "reason": "SEC-02 REFUSED: local file flag " + a + " blocked"}
        if a == "-F" or a.startswith("-F") or a == "-T" or a.startswith("-T"):
            return {"allowed": False, "reason": "SEC-02 REFUSED: local file flag " + a + " blocked"}

        # Block jq env exfiltration, attached -q..., and Go --template / -t
        if (al == "--jq" or a == "-q") and i + 1 < len(args) and "env" in args[i + 1].lower():
            return {"allowed": False, "reason": "SEC-02 REFUSED: --jq cannot read env"}
        if al.startswith("--jq=") and "env" in al:
            return {"allowed": False, "reason": "SEC-02 REFUSED: --jq cannot read env"}
        if a.startswith("-q") and len(a) > 2:
            return {"allowed": False, "reason": "SEC-02 REFUSED: attached -q flag blocked"}
        if al == "--template" or al.startswith("--template=") or a == "-t" or a.startswith("-t"):
            return {"allowed": False, "reason": "SEC-02 REFUSED: template flag " + a + " blocked"}

        # Extract repo from --repo, -R, --repo=..., and attached -R...
        if (al == "--repo" or a == "-R") and i + 1 < len(args):
            repo = args[i + 1]
            repos_seen.append(repo)
            skip_next = True
            continue
        elif al.startswith("--repo="):
            repo = a[7:]
            repos_seen.append(repo)
            continue
        elif a.startswith("-R") and len(a) > 2:
            repo = a[2:]
            repos_seen.append(repo)
            continue

        # Track gh api HTTP method flags (-X / --method)
        if cmd == "api":
            if (a == "-X" or al == "--method") and i + 1 < len(args):
                api_method = args[i + 1].upper()
                skip_next = True
                continue
            elif a.startswith("-X") and len(a) > 2:
                api_method = a[2:].upper()
                continue
            elif al.startswith("--method="):
                api_method = a[9:].upper()
                continue
            elif i >= 1 and not a.startswith("-"):
                api_endpoints.append(a)

        # Block local file paths on gh release upload <tag> <file...>
        if cmd == "release" and sub == "upload" and i >= 2 and not a.startswith("-"):
            release_upload_positionals += 1
            if release_upload_positionals >= 2 or "/" in a or ".." in a or a.startswith("~"):
                return {"allowed": False, "reason": "SEC-02 REFUSED: gh release upload local file path blocked"}

        # Extract any repo reference embedded in URLs, repos/<owner>/<name>, or positional <owner>/<name>
        if i >= 1 and not a.startswith("-"):
            extracted = _extract_repo_from_token(a)
            if extracted:
                repos_seen.append(extracted)
                if not repo:
                    repo = extracted

    # Harden gh api: validate endpoint path, reject % / .., block destructive/mutating methods & child merge
    if cmd == "api":
        if api_method in GH_API_BLOCKED_METHODS:
            return {"allowed": False, "reason": "SEC-02 REFUSED: gh api method " + api_method + " is forbidden"}
        if not api_endpoints:
            return {"allowed": False, "reason": "SEC-02 REFUSED: gh api requires an explicit validated endpoint"}
        for ep in api_endpoints:
            if "%" in ep or ".." in ep or "://" in ep or " " in ep or "\t" in ep:
                return {"allowed": False, "reason": "SEC-02 REFUSED: gh api endpoint contains forbidden sequence"}
            ep_clean = ep.lstrip("/")
            ep_lower = ep_clean.lower()
            parts = ep_clean.split("/")
            if not ep_lower.startswith("repos/") or len(parts) < 3 or not parts[1] or not parts[2]:
                return {"allowed": False, "reason": "SEC-02 REFUSED: gh api endpoint must target repos/<owner>/<name>"}
            ep_repo = parts[1] + "/" + parts[2]
            repos_seen.append(ep_repo)
            if not repo:
                repo = ep_repo
            if is_child and (api_method != "GET" or ep_lower.endswith("/merge") or "/merge/" in ep_lower):
                return {"allowed": False, "reason": "GH REFUSED: child subagent cannot perform mutating/merge gh api calls"}

    # Check EVERY referenced repo against org/owner floor (no last-wins bypass)
    for r in repos_seen:
        rl = r.lower()
        if rl.startswith("https://github.com/"):
            rl = rl[19:]
        elif rl.startswith("http://github.com/"):
            rl = rl[18:]
        elif rl.startswith("github.com/"):
            rl = rl[11:]
        if rl.startswith("mas-bandwidth/") and (owner != "glenn" or domain != "mas-bandwidth"):
            return {"allowed": False, "reason": "SEC-02 REFUSED: repo '" + r + "' requires owner glenn in mas-bandwidth domain"}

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
    if branch.startswith("+"):
        return {"allowed": False, "reason": "PUSH REFUSED: force refspec '" + branch + "' is forbidden"}

    dest = branch
    if ":" in dest:
        dest = dest.split(":")[-1]
    if dest.startswith("+"):
        return {"allowed": False, "reason": "PUSH REFUSED: force refspec '" + branch + "' is forbidden"}
    dest_lower = dest.lower()
    if dest_lower.startswith("refs/heads/"):
        dest_lower = dest_lower[11:]
    if dest_lower in PROTECTED_BRANCHES and (not is_admin or is_child):
        return {"allowed": False, "reason": "PUSH REFUSED: non-admin or child cannot push directly to '" + branch + "'"}
    if not has_trailer:
        return {"allowed": False, "reason": "PUSH REFUSED: missing Author trailer in commit"}
    if not tests_green:
        return {"allowed": False, "reason": "PUSH REFUSED: tests must pass before push"}
    return {"allowed": True, "branch": branch}

def test_ssh_github_policy():
    fleet = {"self_host": "studio", "machines": {"vision": {"address": "10.0.0.2", "domain": "robotgamedevelopers"}, "space": {"address": "10.0.0.3", "domain": "mas-bandwidth"}}}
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
    if not decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["pr", "checks", "1", "--repo", "mas-bandwidth/nexus"]})["allowed"]:
        fail("glenn+mas pr checks should succeed")
    if decide_git_push({"branch": "main", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("non-admin direct push to main must refuse")
    if decide_git_push({"branch": "emma/feat", "force": True, "is_admin": True, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("force push must refuse")
    if not decide_git_push({"branch": "emma/feat", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("clean branch push should succeed")

    # Regression tests: admin_only SSH guard (HIGH #7)
    admin_fleet = {"self_host": "studio", "machines": {"prod": {"address": "10.0.0.9", "domain": "robotgamedevelopers", "admin_only": True}}}
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": False, "is_child": False, "host": "prod"}, admin_fleet)["allowed"]:
        fail("non-admin non-child must be refused admin_only host")
    if decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "is_child": True, "host": "prod"}, admin_fleet)["allowed"]:
        fail("child must be refused admin_only host even if is_admin=True")
    if not decide_ssh_call({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "is_admin": True, "is_child": False, "host": "prod"}, admin_fleet)["allowed"]:
        fail("non-child admin should reach admin_only host")

    # Regression tests: GitHub policy hardening (CRIT #2)
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "repos/mas-bandwidth/emma"]})["allowed"]:
        fail("gh api repos/mas-bandwidth/emma must be refused from robot domain")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "-Rmas-bandwidth/emma"]})["allowed"]:
        fail("attached -Rmas-bandwidth/emma must be refused from robot domain")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "-qenv"]})["allowed"]:
        fail("attached -qenv must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "--template={{.}}"]})["allowed"]:
        fail("--template must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "view", "1", "-t{{.}}"]})["allowed"]:
        fail("attached -t must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["release", "upload", "v1", "/Users/glenn/.ssh/id_ed25519"]})["allowed"]:
        fail("gh release upload with local file path must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "is_child": True, "args": ["api", "-X", "PUT", "repos/robotgamedevelopers/nexus/pulls/1/merge"]})["allowed"]:
        fail("child gh api -X PUT merge must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "-X", "DELETE", "repos/robotgamedevelopers/nexus/issues/1"]})["allowed"]:
        fail("gh api -X DELETE must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "repos/robotgamedevelopers/nexus/../mas-bandwidth/emma"]})["allowed"]:
        fail("gh api path with .. must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "repos/robotgamedevelopers/nexus/%2e%2e/emma"]})["allowed"]:
        fail("gh api path with % must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "--raw-field=a=b", "repos/robotgamedevelopers/nexus/issues"]})["allowed"]:
        fail("gh --raw-field must be refused")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["release", "create", "v1", "--notes-file=/etc/passwd"]})["allowed"]:
        fail("gh --notes-file= must be refused")
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "repos/robotgamedevelopers/nexus/pulls/1"]})["allowed"]:
        fail("clean GET gh api on allowed repo should succeed")

    # Regression tests: protected-branch refspec bypasses (HIGH #3)
    for bad_ref in ["refs/heads/main", "HEAD:main", "+main", "Main", "HEAD:refs/heads/v2", "+emma/feat", ":master"]:
        if decide_git_push({"branch": bad_ref, "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
            fail("non-admin push to protected/force ref '" + bad_ref + "' must refuse")
    if not decide_git_push({"branch": "HEAD:refs/heads/emma/feat", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("clean non-protected refspec push should succeed")
