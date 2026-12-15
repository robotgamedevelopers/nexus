"""Which GitHub login and which ssh key an AI's work runs on, and which repositories and hosts it may reach.

Glenn, 2026-11-30: one central configuration chooses every key and login, a default for all AIs and an optional
entry per AI; no driver or harness chooses one, and nothing falls back to his own logins. Its input is one file the
person keeps, nexus-config/credentials.json in the server directory; the server reads it at every call of
nexus_github, nexus_ssh and git-connect (owner-only, src/server/credentials.cpp readCredentialsFile) and passes it
here parsed, as `file` (None when there is none). An entry names a nova-secrets key, never a value: this module sees
and answers names only, and the server injects the named key into the child it starts.

There are two levels and no third: the default, for every AI, and an AI's own entry, which overrides it. A GitHub
login is the AI's own, else the default's, else the call is refused, naming what to add; an ssh identity is the first
of the AI's own that is for the host, else the first of the default's, else refused. Grants follow the same two
levels: an AI's own repos (or hosts) replace the default's; the admin AI (ais.json, as the server decides it) may
reach every repository and host, still on the credential this file resolves.

The file is read strictly: an unknown field, a login or identity an entry names that the file does not define, a
malformed name, a bad level or a null is refused with an error naming the place, so a typo never resolves to
something else.

git-connect (op "git") names a git host and a repository. The host is one of the closed list (server/git_hosts.star:
github.com, and the hosts of git_hosts in the server profile's config.json), else the call is refused whoever asks,
the admin too. The repository's grant is the one a GitHub call needs (repos), the same on every git host. The identity
toward github.com resolves as every ssh identity does, the AI's own and then the default's; toward any other git host
it is the AI's own and no other: never the default's, and never one that the default or another AI's entry names too
(docs/policy.md, "Git hosts").

models/Credentials.tla is the model of the decision (for_github, for_ssh, for_git); tests/server/credentials_walk.cpp drives
this module through the server's own call (decideCredential) and CredentialsTrace.tla checks its traces.
"""

load("server/git_hosts.star", "GITHUB", "git_target")
load("server/credentials_services.star", "ALNUM", "DIGITS", "FILE", "LOWER", "REFUSED", "check_ai_services", "fields",
     "for_bsky", "for_discord", "for_mail", "is_host", "is_name", "is_secret", "is_str", "new_service_seen",
     "no_credential", "no_grant", "only", "own", "parse_services", "ran", "refused", "service_choice_text",
     "way_out", "where")

# ---------------------------------------------------------------------------------------------------------------------
# Names. Each is a charset test (one lstrip) and a length: what the Go draft's regular expressions said.

def _is_account(s):
    # A GitHub login (or a repository's owner): [A-Za-z0-9][A-Za-z0-9-]{0,38}
    return is_str(s) and len(s) >= 1 and len(s) <= 39 and s[0] in ALNUM and only(s, ALNUM + "-")

def _is_user(s):
    # The user an ssh key logs in as: [a-z_][a-z0-9_-]{0,31}
    return is_str(s) and len(s) >= 1 and len(s) <= 32 and s[0] in LOWER + "_" and only(s, LOWER + DIGITS + "_-")

def _is_repo_part(s):
    return len(s) >= 1 and len(s) <= 100 and only(s, ALNUM + "._-")

def _is_repo(s):
    # owner/name
    if not is_str(s):
        return False
    parts = s.split("/")
    return len(parts) == 2 and _is_account(parts[0]) and _is_repo_part(parts[1])

def _is_repo_pattern(s):
    # owner/name, owner/* or *
    if s == "*":
        return True
    parts = s.split("/")
    return len(parts) == 2 and _is_account(parts[0]) and (parts[1] == "*" or _is_repo_part(parts[1]))

# ---------------------------------------------------------------------------------------------------------------------
# Host patterns: exact names, or patterns as Go's path.Match takes them (*, ?, and [a-z] classes), as
# "*.tailbd3740.ts.net". Starlark has no recursion and no while: a bounded loop, and fast paths for the usual shapes.

def _has_glob(s):
    return "*" in s or "?" in s or "[" in s

def _tokens(p):
    """The pattern as tokens ("*", "?", a one-character literal, or a class: a list of [lo, hi]), or None if bad."""
    out = []
    cls = None  # the class being read, or None outside one
    pending = None  # in a class: a character read, waiting to see whether a range follows
    dash = False
    for i in range(len(p)):
        c = p[i]
        if cls == None:
            if c == "[":
                cls = []
            else:
                out.append(c)
            continue
        if c == "]":
            if dash or (pending == None and not cls):
                return None
            if pending != None:
                cls.append([pending, pending])
            if not cls:
                return None
            out.append(cls)
            cls, pending, dash = None, None, False
            continue
        if c == "-":
            if pending == None or dash:
                return None
            dash = True
            continue
        if c in "*?[":
            return None
        if dash:
            cls.append([pending, c])
            pending, dash = None, False
        else:
            if pending != None:
                cls.append([pending, pending])
            pending = c
    if cls != None:
        return None
    return out

def _is_host_pattern(s):
    return (is_str(s) and len(s) >= 1 and len(s) <= 253 and only(s, ALNUM + "*?.-[]") and
            _tokens(s) != None)

def _one(tok, c):
    if type(tok) == "list":
        for r in tok:
            if r[0] <= c and c <= r[1]:
                return True
        return False
    return tok == "?" or tok == c

def _glob(tokens, s):
    ti, si, star, mark = 0, 0, -1, 0
    for _ in range((len(tokens) + 1) * (len(s) + 1) + 1):
        if si >= len(s):
            break
        if ti < len(tokens) and tokens[ti] == "*":
            star, mark, ti = ti, si, ti + 1
        elif ti < len(tokens) and _one(tokens[ti], s[si]):
            ti, si = ti + 1, si + 1
        elif star >= 0:
            mark += 1
            ti, si = star + 1, mark
        else:
            return False
    if si < len(s):
        return False
    for tok in tokens[ti:]:
        if tok != "*":
            return False
    return True

def _matches(pattern, host):
    if not _has_glob(pattern):
        return pattern == host
    rest = pattern[1:]
    if pattern[0] == "*" and not _has_glob(rest):
        return host.endswith(rest)
    tokens = _tokens(pattern)
    return tokens != None and _glob(tokens, host)

def _host_matches(patterns, host):
    for p in patterns:
        if _matches(p, host):
            return True
    return False

# ---------------------------------------------------------------------------------------------------------------------
# Parse: the file as the server read it, checked whole before anything resolves.

def _strings(value):
    if type(value) != "list":
        return False
    for v in value:
        if not is_str(v):
            return False
    return True

def _check_hosts(hosts, path):
    if not _strings(hosts):
        return where(path) + " must be a list of host names or patterns"
    for h in hosts:
        if not _is_host_pattern(h):
            return where(path) + ": " + repr(h) + " is not a host name or pattern"
    return None

def _check_entry(c, e, path, is_default=False):
    if is_default and type(e) == "dict":
        if "discord" in e:
            return (where("default.discord") +
                    " is not allowed; every AI must have its own Discord bot account in ais.<ai>.discord")
        if "mail" in e:
            return where("default.mail") + " is not allowed: each AI must have its own Mox mailbox in ais.<ai>.mail"
        if "bsky" in e:
            return where("default.bsky") + " is not allowed: each AI must have its own Bluesky account in ais.<ai>.bsky"
    allowed = ["github", "ssh", "repos", "hosts"] + ([] if is_default else ["bsky", "discord", "mail"])
    err = fields(e, allowed, path)
    if err:
        return err
    if "github" in e:
        g = e["github"]
        if not is_str(g):
            return where(path + ".github") + " must be a login's name (one login per AI, never per repository)"
        if g not in c["logins"]:
            return where(path + ".github") + " names " + repr(g) + ", which logins does not define"
    if "ssh" in e:
        if not _strings(e["ssh"]):
            return where(path + ".ssh") + " must be a list of identities' names"
        for s in e["ssh"]:
            if s not in c["identities"]:
                return where(path + ".ssh") + " names " + repr(s) + ", which identities does not define"
    if not is_default and "discord" in e:
        d = e["discord"]
        if not is_str(d):
            return where(path + ".discord") + " must be a Discord bot's name (one bot per AI)"
        if d not in c["discord"]:
            return where(path + ".discord") + " names " + repr(d) + ", which discord does not define"
    if not is_default and "mail" in e:
        m = e["mail"]
        if not is_str(m):
            return where(path + ".mail") + " must be a Mox mailbox entry name (one per AI)"
        if m not in c["mail"]:
            return where(path + ".mail") + " names " + repr(m) + ", which mail does not define"
    if not is_default and "bsky" in e:
        b = e["bsky"]
        if not is_str(b):
            return where(path + ".bsky") + " must be a Bluesky entry name (one per AI)"
        if b not in c["bsky"]:
            return where(path + ".bsky") + " names " + repr(b) + ", which bsky does not define"
    if "repos" in e:
        repos = e["repos"]
        if type(repos) != "dict":
            return where(path + ".repos") + " must be an object of repository: level"
        for r in repos:
            level = repos[r]
            if not _is_repo_pattern(r) or (level != "read" and level != "write"):
                return (where(path + ".repos") + ": " + repr(r) + ": " + repr(level) +
                        "; a repository is owner/name, owner/* or *, and its level read or write")
    if "hosts" in e:
        err = _check_hosts(e["hosts"], path + ".hosts")
        if err:
            return err
    return None

def parse(file):
    """file: credentials.json as parsed, or None when there is none (nothing is configured). (config, None) or
    (None, the error naming the place)."""
    if file == None:
        file = {}
    err = fields(file, ["logins", "identities", "bsky", "discord", "mail", "default", "ais"], "the file")
    if err:
        return None, err
    c = {"logins": file.get("logins", {}), "identities": file.get("identities", {}),
         "bsky": file.get("bsky", {}), "discord": file.get("discord", {}), "mail": file.get("mail", {}),
         "default": file.get("default", {}), "ais": file.get("ais", {})}
    for key in ["logins", "identities", "bsky", "discord", "mail", "ais"]:
        if type(c[key]) != "dict":
            return None, where(key) + " must be an object of names"
    for n in c["logins"]:
        l = c["logins"][n]
        if (not is_name(n) or fields(l, ["account", "secret"], "logins." + n) != None or
            not _is_account(l.get("account")) or not is_secret(l.get("secret"))):
            return None, (where("logins.") + n + " needs a name, \"account\" (the GitHub login) and \"secret\" " +
                          "(a nova-secrets key name)")
    for n in c["identities"]:
        i = c["identities"][n]
        if (not is_name(n) or fields(i, ["secret", "user", "hosts"], "identities." + n) != None or
            not is_secret(i.get("secret")) or not _is_user(i.get("user")) or not _strings(i.get("hosts")) or
            not i["hosts"]):
            return None, (where("identities.") + n + " needs a name, \"secret\" (a nova-secrets key name), " +
                          "\"user\" and \"hosts\"")
        err = _check_hosts(i["hosts"], "identities." + n + ".hosts")
        if err:
            return None, err
    err = parse_services(c)
    if err:
        return None, err
    err = _check_entry(c, c["default"], "default", True)
    if err:
        return None, err
    seen = new_service_seen()
    for ai in c["ais"]:
        if not is_name(ai):
            return None, where("ais") + ": " + repr(ai) + " is not an AI's name"
        err = _check_entry(c, c["ais"][ai], "ais." + ai, False)
        if err:
            return None, err
        err = check_ai_services(c, ai, seen)
        if err:
            return None, err
    return c, None

# ---------------------------------------------------------------------------------------------------------------------
# The decision. A choice is {kind, name, account, secret, from}: names only. A refusal is {outcome, why}.

def choice_text(ch):
    """A credential as the log line and show print it: names only."""
    if ch["kind"] == "ssh":
        return "ssh=" + ch["name"] + " user=" + ch["account"] + " key=" + ch["secret"] + " from=" + ch["from"]
    if ch["kind"] in ("discord", "mail", "bsky"):
        return service_choice_text(ch)
    return "github=" + ch["name"] + " account=" + ch["account"] + " key=" + ch["secret"] + " from=" + ch["from"]

def github(c, ai):
    """The login ai's GitHub work runs on: its own, else the default's, else a refusal naming what to add."""
    for e, level in [(own(c, ai), "ai"), (c["default"], "default")]:
        n = e.get("github", "")
        if n:
            l = c["logins"][n]
            return ran("github", n, l["account"], l["secret"], level)
    return no_credential("no GitHub login for " + ai + ": set ais." + ai + ".github or default.github in " +
                         "nexus-config/" + FILE)

def ssh(c, ai, host):
    """The identity ai's ssh to host runs on: the first of its own that is for host, else the first of the
    default's, else a refusal naming what to add."""
    if not is_host(host):
        return no_grant(repr(host) + " is not a host name")
    for e, level in [(own(c, ai), "ai"), (c["default"], "default")]:
        for n in e.get("ssh", []):
            i = c["identities"][n]
            if _host_matches(i["hosts"], host):
                return ran("ssh", n, i["user"], i["secret"], level)
    return no_credential("no ssh identity for " + ai + " is for " + host + ": name one whose hosts match in ais." +
                         ai + ".ssh or default.ssh in nexus-config/" + FILE)

def _repos(c, ai):
    e = own(c, ai)
    if "repos" in e:
        return e["repos"], "ais." + ai + ".repos"
    return c["default"].get("repos", None), "default.repos"

def _hosts(c, ai):
    e = own(c, ai)
    if "hosts" in e:
        return e["hosts"], "ais." + ai + ".hosts"
    return c["default"].get("hosts", None), "default.hosts"

def level(c, ai, admin, repo):
    """What ai may do in repo: "write", "read" or "" (nothing). The admin AI may write every repository; any other
    AI holds the highest level among its grants' patterns that match (owner/name, owner/*, *)."""
    if admin:
        return "write"
    grants, _ = _repos(c, ai)
    grants = grants or {}
    owner = repo.split("/")[0]
    found = ""
    for p in [repo, owner + "/*", "*"]:
        g = grants.get(p, "")
        if g == "write":
            return "write"
        if g == "read":
            found = "read"
    return found

def repo_grant(c, ai, admin, repo, write):
    """None when ai may read repo (or write it, when write), else the refusal naming the grant to add."""
    if not _is_repo(repo):
        return no_grant(repr(repo) + " is not a repository (owner/name)")
    have = level(c, ai, admin, repo)
    if have == "write" or (have == "read" and not write):
        return None
    _, where_repos = _repos(c, ai)
    want = "write" if write else "read"
    return no_grant(ai + " may not " + want + " " + repo + "; " +
                    way_out("adding \"" + repo + "\": \"" + want + "\" to " + where_repos + " in nexus-config/" + FILE,
                            want + " access to " + repo))

def host_grant(c, ai, admin, host):
    """None when ai may reach host, else the refusal naming the grant to add. The admin AI may reach every host."""
    if not is_host(host):
        return no_grant(repr(host) + " is not a host name")
    grants, where_hosts = _hosts(c, ai)
    if admin or _host_matches(grants or [], host):
        return None
    return no_grant(ai + " may not reach " + host + "; " +
                    way_out("adding \"" + host + "\" to " + where_hosts + " in nexus-config/" + FILE, "ssh to " + host))

def for_github(c, ai, admin, repo, write):
    """The decision for a GitHub call of ai's on repo: the grant first, so an AI without it learns nothing of the
    logins, then the login. models/Credentials.tla GitHubCall."""
    refusal = repo_grant(c, ai, admin, repo, write)
    if refusal:
        return refusal
    return github(c, ai)

def for_ssh(c, ai, admin, host):
    """The decision for an ssh call of ai's to host: the grant, then the identity. models/Credentials.tla SSHCall."""
    refusal = host_grant(c, ai, admin, host)
    if refusal:
        return refusal
    return ssh(c, ai, host)

def _git_ident(c, e, target):
    """The first identity entry e names that is for the git host `target`: its hosts match, and its user is the
    host's. None when there is none."""
    for n in e.get("ssh", []):
        i = c["identities"][n]
        if i["user"] == target["user"] and _host_matches(i["hosts"], target["host"]):
            return n
    return None

def _named_by(c, ai, name):
    """Who else names identity `name`: "default.ssh", or another AI's "ais.<ai>.ssh"; "" when it is ai's alone."""
    if name in c["default"].get("ssh", []):
        return "default.ssh"
    for other in c["ais"]:
        if other != ai and name in c["ais"][other].get("ssh", []):
            return "ais." + other + ".ssh"
    return ""

def git_ident(c, ai, target):
    """The identity ai's git toward the git host `target` runs on. github.com: the first of its own that is for it,
    else the first of the default's. Any other git host: ai's own alone, one nobody else names."""
    host = target["host"]
    levels = [(own(c, ai), "ai")]
    if host == GITHUB:
        levels.append((c["default"], "default"))
    for e, level in levels:
        n = _git_ident(c, e, target)
        if n == None:
            continue
        if host != GITHUB:
            shared = _named_by(c, ai, n)
            if shared:
                return no_credential("identity " + n + " is not " + ai + "'s alone (" + shared + " names it too): " +
                                     "an AI's identity for " + host + " is its own, never the default's and never " +
                                     "shared; give " + ai + " one of its own in ais." + ai + ".ssh in nexus-config/" + FILE)
        i = c["identities"][n]
        return ran("ssh", n, i["user"], i["secret"], level)
    if host == GITHUB:
        return no_credential("no ssh identity for " + ai + " is for " + host + " as " + target["user"] +
                             ": name one whose hosts match in ais." + ai + ".ssh or default.ssh in nexus-config/" + FILE)
    return no_credential("no ssh identity of " + ai + "'s own is for " + host + " as " + target["user"] +
                         ": name one whose hosts match in ais." + ai + ".ssh in nexus-config/" + FILE +
                         " (never the default's: an AI reaches " + host + " on its own identity alone)")

def for_git(c, config, ai, admin, host, repo, write):
    """The decision for a git-connect call of ai's toward host on repo: the host first (the closed list, whoever
    asks), then the repository's grant, then the identity. models/Credentials.tla GitCall."""
    target, why = git_target(config or {}, host)
    if why:
        return refused("refused-host", why)
    refusal = repo_grant(c, ai, admin, repo, write)
    if refusal:
        return refusal
    return git_ident(c, ai, target)

def _field(s):
    s = str(s)
    if s and only(s, ALNUM + "._-/:@*"):
        return s
    return repr(s)

def log_line(op, ai, target, answer):
    """The decision as one line of the server's log: names only, never a value."""
    head = "credentials " + _field(op) + " ai=" + _field(ai) + " target=" + _field(target) + " "
    if answer["outcome"] == "ran":
        return head + "ran " + choice_text(answer)
    return head + answer["outcome"] + ": " + answer["why"].replace("\n", " ")

# ---------------------------------------------------------------------------------------------------------------------
# Show: what the configuration gives each AI, by name only.

def show(c, ais):
    """Each AI's GitHub login, ssh identities, repositories and hosts, each with the level it came from. ais is every
    AI the server knows (ais.json) and whether it is the admin; an AI the file names that the server does not know is
    shown too, marked so."""
    names = sorted({n: True for n in list(ais.keys()) + list(c["ais"].keys())}.keys())
    out = []
    for ai in names:
        admin = ais.get(ai, False)
        head = ai
        if admin:
            head += " (admin)"
        if ai not in ais:
            head += " (not in ais.json)"
        out.append(head)
        g = github(c, ai)
        if g["outcome"] == "ran":
            out.append("  " + choice_text(g))
        else:
            out.append("  github: " + g["why"])
        seen = {}
        for e, level in [(own(c, ai), "ai"), (c["default"], "default")]:
            for n in e.get("ssh", []):
                if n not in seen:
                    seen[n] = True
                    i = c["identities"][n]
                    out.append("  ssh=" + n + " user=" + i["user"] + " key=" + i["secret"] + " from=" + level +
                               " for " + " ".join(i["hosts"]))
        if not seen:
            out.append("  ssh: no identity: name one in ais." + ai + ".ssh or default.ssh")
        if own(c, ai).get("discord", ""):
            out.append("  " + choice_text(for_discord(c, ai)))
        if own(c, ai).get("mail", ""):
            out.append("  " + choice_text(for_mail(c, ai)))
        if own(c, ai).get("bsky", ""):
            out.append("  " + choice_text(for_bsky(c, ai)))
        if admin:
            out.append("  repos: every repository, write (admin)")
            out.append("  hosts: every host (admin)")
            continue
        grants, where_repos = _repos(c, ai)
        if not grants:
            out.append("  repos: none (" + where_repos + ")")
        else:
            out.append("  repos: " + ", ".join(sorted([r + " " + grants[r] for r in grants])) + " (" + where_repos + ")")
        hosts, where_hosts = _hosts(c, ai)
        if not hosts:
            out.append("  hosts: none (" + where_hosts + ")")
        else:
            out.append("  hosts: " + " ".join(hosts) + " (" + where_hosts + ")")
    return "\n".join(out) + "\n" if out else ""

# ---------------------------------------------------------------------------------------------------------------------
# The server's event.

def credentials(context, config = None):
    """context: op ("github", "ssh", "git" or "show"), file (credentials.json parsed, or None), and for a call ai,
    admin, target (owner/name, or a host) and write, and for git also host (the git host); for show, ais ({name:
    admin}). config is the server profile's config.json (git reads its git_hosts). A call answers the decision and its
    log line; a file that does not parse is refused whole ("refused-config"), naming the place. Show answers {text}."""
    op = context["op"]
    c, err = parse(context.get("file"))
    if op == "show":
        if err:
            return {"text": REFUSED + ": " + err + "\n"}
        return {"text": show(c, context.get("ais", {}))}
    ai = context["ai"]
    target = context["target"]
    if err:
        answer = refused("refused-config", err)
    elif op == "github":
        answer = for_github(c, ai, context.get("admin", False), target, context.get("write", False))
    elif op == "ssh":
        answer = for_ssh(c, ai, context.get("admin", False), target)
    elif op == "git":
        host = context.get("host", "")
        answer = for_git(c, config, ai, context.get("admin", False), host, target, context.get("write", False))
        target = str(host) + ":" + str(target)
    elif op == "discord":
        answer = for_discord(c, ai)
    elif op == "mail":
        answer = for_mail(c, ai)
    elif op == "bsky":
        answer = for_bsky(c, ai)
    else:
        fail("credentials: no operation named " + repr(op) + " (github, ssh, git, bsky, discord, mail or show)")
    answer["line"] = log_line(op, ai, target, answer)
    return answer
