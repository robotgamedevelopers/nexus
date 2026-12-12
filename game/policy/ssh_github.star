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
GH_FILE_FLAGS = ["--input", "--body-file", "--field", "--notes-file", "--recover", "--attach", "--template", "-F", "-T"]
PROTECTED_BRANCHES = ["main", "master", "v2"]

def _normalize_repo(raw):
    s = raw.strip()
    low = s.lower()
    if low.startswith("https://github.com/"):
        s = s[19:]
    elif low.startswith("http://github.com/"):
        s = s[18:]
    elif low.startswith("github.com/"):
        s = s[11:]
    elif "://" in s or s.startswith("//"):
        return None
    s = s.lstrip("/")
    for sep in ["?", "#"]:
        if sep in s:
            s = s.partition(sep)[0]
    parts = s.split("/")
    if len(parts) < 2 or not parts[0] or not parts[1]:
        return ""
    if parts[0] in [".", ".."] or parts[1] in [".", ".."]:
        return None
    repo = parts[1][:-4] if parts[1].lower().endswith(".git") else parts[1]
    if not repo:
        return None
    return parts[0] + "/" + repo

def _short_letters(arg):
    if not arg.startswith("-") or arg.startswith("--"):
        return ""
    alpha = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
    out = ""
    for i in range(1, len(arg)):
        if arg[i] not in alpha:
            break
        out += arg[i]
    return out

def normalize_fleet_host(raw):
    name = raw.lower().rstrip(".")
    if name.endswith(".ts.net"):
        parts = name.split(".")
        if len(parts) == 4:
            return parts[0]
    return name

def decide_ssh_call(context, fleet):
    ai = context.get("ai", "")
    owner = context.get("owner", "").lower()
    org = context.get("workspace_org", "")
    is_child = bool(context.get("is_child", False))
    host = normalize_fleet_host(context.get("host", ""))
    action = context.get("action", "run")

    domain = classify_domain(org)
    if not host:
        return {"allowed": False, "reason": "SSH REFUSED: empty fleet host"}

    self_names = []
    self_host = normalize_fleet_host(fleet.get("self_host", ""))
    if self_host:
        self_names.append(self_host)
    for sa in fleet.get("self_addresses", []):
        nsa = normalize_fleet_host(sa)
        if nsa and nsa not in self_names:
            self_names.append(nsa)
    if host in self_names:
        return {"allowed": False, "reason": "SSH REFUSED: cannot target local host '" + host + "'"}

    machines = fleet.get("machines", {})
    if host not in machines:
        return {"allowed": False, "reason": "SSH REFUSED: unknown fleet host '" + host + "'"}

    m = machines[host]
    m_addr = normalize_fleet_host(m.get("address", ""))
    if m_addr and m_addr in self_names:
        return {"allowed": False, "reason": "SSH REFUSED: cannot target local host '" + host + "'"}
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

    repos = []
    init_repo = context.get("repo", "")
    if init_repo:
        norm_init = _normalize_repo(init_repo)
        if norm_init == None or not norm_init:
            return {"allowed": False, "reason": "SEC-02 REFUSED: invalid repository '" + init_repo + "'"}
        repos.append(norm_init)

    after_dd = False
    positionals = []
    skip_next = False
    for i in range(len(args)):
        a = args[i]
        al = a.lower()
        if skip_next:
            skip_next = False
            continue
        if not after_dd and a == "--":
            after_dd = True
            continue
        if after_dd or not a.startswith("-") or a == "-":
            if al.startswith("@"):
                return {"allowed": False, "reason": "SEC-02 REFUSED: local file argument " + a + " blocked"}
            if i > 0 and (i > 1 or allowed_subs == None):
                positionals.append(a)
            continue

        flag = al.partition("=")[0]
        letters = _short_letters(a)
        if flag in ["--web", "-w", "--editor", "-e"]:
            return {"allowed": False, "reason": "SEC-02 REFUSED: interactive flag " + a + " blocked"}
        if (flag in GH_FILE_FLAGS or "F" in letters or "T" in letters or "=@" in al or
                (len(a) > 2 and (a.startswith("-F") or a.startswith("-T")))):
            return {"allowed": False, "reason": "SEC-02 REFUSED: local file flag " + a + " blocked"}
        if (flag == "--jq" or flag == "-q") and i + 1 < len(args) and "=" not in a:
            if "env" in args[i + 1].lower():
                return {"allowed": False, "reason": "SEC-02 REFUSED: --jq cannot read env"}
        elif flag == "--jq" and "=" in a:
            if "env" in a.partition("=")[2].lower():
                return {"allowed": False, "reason": "SEC-02 REFUSED: --jq cannot read env"}
        elif "q" in letters:
            q_idx = a.find("q")
            rest = a[q_idx + 1:]
            if rest:
                if "env" in rest.lower():
                    return {"allowed": False, "reason": "SEC-02 REFUSED: --jq cannot read env"}
            elif i + 1 < len(args) and "env" in args[i + 1].lower():
                return {"allowed": False, "reason": "SEC-02 REFUSED: --jq cannot read env"}

        repo_val = None
        if flag in ["--repo", "-r"] and a in ["--repo", "-R"]:
            if i + 1 >= len(args):
                return {"allowed": False, "reason": "SEC-02 REFUSED: " + a + " requires a repository"}
            repo_val = args[i + 1]
            skip_next = True
        elif al.startswith("--repo="):
            repo_val = a[7:]
        elif a.startswith("-R") and len(a) > 2:
            repo_val = a[2:]
        if repo_val != None:
            norm = _normalize_repo(repo_val)
            if norm == None or not norm:
                return {"allowed": False, "reason": "SEC-02 REFUSED: invalid repository '" + repo_val + "'"}
            repos.append(norm)
        elif cmd == "api" and "=" not in a and (
                flag in ["--raw-field", "--method", "--header", "--jq", "--hostname", "--cache", "--preview"] or
                a in ["-f", "-X", "-H", "-q", "-p"]):
            skip_next = True

    if cmd == "api":
        ep_candidates = [p for p in positionals if not p.startswith("-")]
        if len(ep_candidates) != 1:
            return {"allowed": False, "reason": "SEC-02 REFUSED: gh api requires exactly one relative endpoint argument"}
        for ep in ep_candidates:
            if "://" in ep or ep.startswith("//"):
                return {"allowed": False, "reason": "SEC-02 REFUSED: gh api absolute URLs are not allowed"}
            ep_path = ep.partition("?")[0].partition("#")[0].lstrip("/")
            ep_low = ep_path.lower()
            if (not ep_path or ".." in ep_path.split("/") or "\\" in ep_path or
                    "%2e" in ep_low or "%2f" in ep_low or "%5c" in ep_low or "%25" in ep_low):
                return {"allowed": False, "reason": "SEC-02 REFUSED: invalid gh api endpoint path"}
            if ep_low == "graphql" or ep_low.startswith("graphql/"):
                return {"allowed": False, "reason": "SEC-02 REFUSED: gh api graphql is disallowed"}
            if ep_low.startswith("repos/"):
                norm = _normalize_repo(ep_path[6:])
                if norm == None or not norm:
                    return {"allowed": False, "reason": "SEC-02 REFUSED: invalid owner/repo in gh api endpoint"}
                repos.append(norm)
            elif ep_low.startswith("orgs/"):
                org = ep_path[5:].split("/")[0]
                if not org or org in [".", ".."]:
                    return {"allowed": False, "reason": "SEC-02 REFUSED: invalid org in gh api endpoint"}
                repos.append(org + "/*")
            else:
                return {"allowed": False, "reason": "SEC-02 REFUSED: gh api endpoint must target repos/<owner>/<repo> or orgs/<org>"}
    elif cmd == "repo" and sub == "view":
        for pos in positionals:
            norm = _normalize_repo(pos)
            if norm == None:
                return {"allowed": False, "reason": "SEC-02 REFUSED: invalid repository '" + pos + "'"}
            if norm:
                repos.append(norm)
    else:
        for pos in positionals:
            pl = pos.lower()
            if pl.startswith("https://github.com/") or pl.startswith("http://github.com/") or pl.startswith("github.com/"):
                norm = _normalize_repo(pos)
                if norm == None or not norm:
                    return {"allowed": False, "reason": "SEC-02 REFUSED: invalid GitHub URL repository"}
                repos.append(norm)

    repo = ""
    for r in repos:
        if r.lower().startswith("mas-bandwidth/") and (owner != "glenn" or domain != "mas-bandwidth"):
            return {"allowed": False, "reason": "SEC-02 REFUSED: repo '" + r + "' requires owner glenn in mas-bandwidth domain"}
        if not repo:
            repo = r
        elif repo.lower() != r.lower():
            return {"allowed": False, "reason": "SEC-02 REFUSED: conflicting repository targets ('" + repo + "' vs '" + r + "')"}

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

    b = branch.strip().rstrip("/")
    short_branch = b[11:] if b.lower().startswith("refs/heads/") else b
    if force:
        return {"allowed": False, "reason": "PUSH REFUSED: force-push is forbidden"}
    if short_branch.lower() in PROTECTED_BRANCHES and (not is_admin or is_child):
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
    if decide_github_call({"owner": "patrick", "workspace_org": "robotgamedevelopers", "args": ["pr", "list", "-Rmas-bandwidth/nexus"]})["allowed"]:
        fail("attached -R mas-bandwidth must refuse")
    if decide_github_call({"owner": "patrick", "workspace_org": "robotgamedevelopers", "args": ["repo", "view", "mas-bandwidth/nexus"]})["allowed"]:
        fail("repo view mas-bandwidth must refuse")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["api", "graphql", "-f", "query=mutation { deleteRef(input:{}) { clientMutationId } }"]})["allowed"]:
        fail("gh api graphql must refuse")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["pr", "list", "-R", "robotgamedevelopers/nexus", "-q$ENV"]})["allowed"]:
        fail("-q$ENV must refuse")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["release", "create", "v1", "-R", "robotgamedevelopers/nexus", "--notes-file=/etc/passwd"]})["allowed"]:
        fail("--notes-file= must refuse")
    if decide_git_push({"branch": "refs/heads/main", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("refs/heads/main push must refuse")
    if decide_github_call({"owner": "patrick", "workspace_org": "robotgamedevelopers", "args": ["api", "repos/mas-bandwidth/nexus/issues?state=open"]})["allowed"]:
        fail("gh api with query param '=' must not bypass mas-bandwidth guard")
    if decide_github_call({"owner": "glenn", "workspace_org": "mas-bandwidth", "args": ["api", "graphql?x=1"]})["allowed"]:
        fail("gh api graphql?x=1 must refuse")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "user/keys"]})["allowed"]:
        fail("gh api non-repos/orgs endpoint user/keys must refuse")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "repos/robotgamedevelopers/nexus\\..\\..\\user/keys"]})["allowed"]:
        fail("gh api backslash traversal must refuse")
    if decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "repos/robotgamedevelopers/nexus/%252e%252e/user/keys"]})["allowed"]:
        fail("gh api double-encoded %252e traversal must refuse")
    if not decide_github_call({"owner": "glenn", "workspace_org": "robotgamedevelopers", "args": ["api", "repos/robotgamedevelopers/nexus/issues?state=open", "-f", "title=hi"]})["allowed"]:
        fail("valid gh api repos/ with query param and -f should succeed")
    if decide_git_push({"branch": "REFS/HEADS/MAIN", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("REFS/HEADS/MAIN push must refuse")
    if decide_git_push({"branch": "refs/heads/v2/", "force": False, "is_admin": False, "is_child": False, "has_author_trailer": True, "tests_green": True})["allowed"]:
        fail("refs/heads/v2/ trailing-slash push must refuse")
