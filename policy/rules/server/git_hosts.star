"""The git hosts an AI's git reaches through git-connect: a closed list (docs/policy.md, "Git hosts").

github.com is always on it, as it was when it was the only one: user git, port 22, its key known as github.com. It
cannot be redefined. Every other host is one the person names in the server profile's config.json:

  "git_hosts": {"git.example.net": {"user": "git", "port": 22, "host_key": "git.example.net",
                                    "aliases": {"<ai>": "<that AI's own ssh alias for this host>"},
                                    "repos": {"<ai>": ["<owner>/<name>", "<owner>/*"]}}}

`user` is the login git's ssh uses there, `port` its ssh port, `host_key` the name its key is pinned under in the
known_hosts file (never learned at a call: StrictHostKeyChecking is yes). `aliases` is for the drivers' grant
(policy/nexus_policy.py git_route), which runs ssh on the server login's ssh setup: the alias whose key is that AI's
own; no two AIs of a host share one. `repos` is for the drivers' grant too: the repositories beyond its home an AI's
extra route there reaches (policy/nexus_policy.py git_extra_routes), each "owner/name" or "owner/*". A host that is
not on the list is refused, whoever asks and whatever asks for it: nothing the walled side says adds one.

The list is read strictly: an unknown field, a malformed name, port or repos entry, github.com named, or an alias given
to two AIs refuses every call to a configured host, naming the place; github.com still answers as it always did.

No time, no files, no network: pure functions of the configuration and the remote's text.
"""

UPPER = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
LOWER = "abcdefghijklmnopqrstuvwxyz"
DIGITS = "0123456789"
ALNUM = UPPER + LOWER + DIGITS

GITHUB = "github.com"
KEY = "git_hosts"

def _only(s, chars):
    return s.lstrip(chars) == ""

def is_git_host(s):
    # A host's name as the list and a remote spell it: lower case, [a-z0-9][a-z0-9.-]{0,252}, no "..": never an
    # option ("-oProxyCommand=...") and never two spellings of one host.
    return (type(s) == "string" and len(s) >= 1 and len(s) <= 253 and s[0] in LOWER + DIGITS and
            _only(s, LOWER + DIGITS + ".-") and ".." not in s)

def _is_user(s):
    # The login git's ssh uses on the host: [a-z_][a-z0-9_-]{0,31}
    return (type(s) == "string" and len(s) >= 1 and len(s) <= 32 and s[0] in LOWER + "_" and
            _only(s, LOWER + DIGITS + "_-"))

def _is_ai(s):
    return type(s) == "string" and len(s) >= 1 and len(s) <= 64 and s[0] in ALNUM and _only(s, ALNUM + "._-")

# The most repositories one AI's extra route on one host lists (nexus_policy GIT_REPOS_MAX).
REPOS_MAX = 256

def is_repo_pattern(s):
    # One entry of an extra route's list: "owner/name" or "owner/*" (nexus_policy is_git_repo_pattern): the owner and
    # name as a remote spells them, no "..", no "%", one "/", no ".git" at the end; case kept, matched exactly.
    if type(s) != "string" or len(s) > 512:
        return False
    parts = s.split("/")
    if len(parts) != 2:
        return False
    owner, name = parts[0], parts[1]
    if not owner or owner[0] not in ALNUM or not _only(owner, ALNUM + "_-"):
        return False
    if name == "*":
        return True
    return bool(name) and _only(name, ALNUM + "._-") and name != "." and ".." not in name and not name.endswith(".git")

def github_target():
    return {"host": GITHUB, "address": GITHUB, "user": "git", "port": 22, "host_key": GITHUB}

def git_hosts(config):
    """(the configured hosts, None), each {host, address, user, port, host_key, aliases}, or (None, the error naming
    the place). github.com is not among them: it is built in (github_target)."""
    listed = config.get(KEY, {}) if type(config) == "dict" else {}
    if type(listed) != "dict":
        return None, "config.json: " + KEY + " must be an object of host names"
    out = {}
    for host in listed:
        place = "config.json: " + KEY + "." + str(host)
        if not is_git_host(host):
            return None, "config.json: " + KEY + ": " + repr(host) + " is not a host name (lower case letters, digits, '.' and '-')"
        if host == GITHUB:
            return None, place + " is built in (user git, port 22, its key known as github.com) and cannot be redefined"
        entry = listed[host]
        if type(entry) != "dict":
            return None, place + " must be an object of user, port, host_key and aliases"
        for key in entry:
            if key not in ("user", "port", "host_key", "aliases", "repos"):
                return None, place + ": unknown field " + repr(key) + " (it may hold user, port, host_key, aliases, repos)"
        if not _is_user(entry.get("user")):
            return None, place + ".user must be the login git's ssh uses there (as \"git\")"
        port = entry.get("port")
        if type(port) != "int" or port < 1 or port > 65535:
            return None, place + ".port must be the host's ssh port, a whole number from 1 to 65535"
        if not is_git_host(entry.get("host_key")):
            return None, place + ".host_key must be the name the host's key is pinned under in known_hosts"
        aliases = entry.get("aliases", {})
        if type(aliases) != "dict":
            return None, place + ".aliases must be an object of AI name: that AI's own ssh alias"
        owner = {}
        for ai in aliases:
            alias = aliases[ai]
            if not _is_ai(ai) or not is_git_host(alias):
                return None, place + ".aliases: " + repr(ai) + ": " + repr(alias) + " is not an AI's name and its ssh alias"
            if alias in owner:
                return None, (place + ".aliases gives " + repr(alias) + " to " + owner[alias] + " and " + ai +
                              ": an AI's identity for a git host is its own, never shared")
            owner[alias] = ai
        repos = entry.get("repos", {})
        if type(repos) != "dict":
            return None, place + ".repos must be an object of AI name: a list of \"owner/name\" or \"owner/*\""
        for ai in repos:
            patterns = repos[ai]
            if not _is_ai(ai):
                return None, place + ".repos: " + repr(ai) + " is not an AI's name"
            if type(patterns) != "list" or len(patterns) < 1 or len(patterns) > REPOS_MAX:
                return None, (place + ".repos." + ai + " must be a list of 1 to " + str(REPOS_MAX) +
                              " repositories, each \"owner/name\" or \"owner/*\"")
            seen = {}
            for pattern in patterns:
                if not is_repo_pattern(pattern):
                    return None, (place + ".repos." + ai + ": " + repr(pattern) + " is not \"owner/name\" or " +
                                  "\"owner/*\" (letters, digits, '.', '_' and '-'; no '..', no .git at the end)")
                if pattern in seen:
                    return None, place + ".repos." + ai + " names one repository twice"
                seen[pattern] = True
        out[host] = {"host": host, "address": host, "user": entry["user"], "port": port,
                     "host_key": entry["host_key"], "aliases": dict(aliases),
                     "repos": {ai: list(repos[ai]) for ai in repos}}
    return out, None

def git_target(config, host):
    """(the target git-connect reaches for `host`, None): {host, address, user, port, host_key}; or (None, why): the
    host is not on the closed list, or the list does not read."""
    if host == GITHUB:
        return github_target(), None
    if not is_git_host(host):
        return None, repr(host) + " is not a git host's name."
    hosts, err = git_hosts(config)
    if err:
        return None, err
    if host not in hosts:
        return None, (host + " is not a git host this server reaches: the list is closed (github.com, and the hosts " +
                      "of " + KEY + " in the server profile's config.json).")
    t = hosts[host]
    return {"host": t["host"], "address": t["address"], "user": t["user"], "port": t["port"],
            "host_key": t["host_key"]}, None

REPO_CHARS = ALNUM + "._-"

def _repository(path):
    """owner/name from a remote's path (owner/name or owner/name.git, one trailing '/'), or None."""
    if path.endswith("/"):
        path = path[:-1]
    if path.endswith(".git"):
        path = path[:-4]
    parts = path.split("/")
    if len(parts) != 2:
        return None
    owner, name = parts[0], parts[1]
    if (not owner or not name or owner[0] not in ALNUM or not _only(owner, ALNUM + "_-") or
        not _only(name, REPO_CHARS) or name == "." or ".." in name or len(path) > 512):
        return None
    return path

def split_remote(remote):
    """A repository's remote as git spells it, taken apart: {scheme, user, host, port, repository}, port 0 when the
    remote names none; or None when it is no spelling this reads. The spellings: scp-like ([user@]host:owner/name),
    ssh:// (ssh://[user@]host[:port]/owner/name) and https:// (https://host/owner/name), each with or without .git."""
    if type(remote) != "string" or len(remote) > 1024:
        return None
    for c in remote.elems():
        if c <= " " or c == "\\" or c == "\x7f":
            return None
    scheme, user, port = "scp", "", 0
    if remote.startswith("ssh://") or remote.startswith("https://"):
        scheme = "ssh" if remote.startswith("ssh://") else "https"
        rest = remote[len(scheme) + 3:]
        authority, slash, path = rest.partition("/")
        if slash != "/":
            return None
        if "@" in authority:
            user, _, authority = authority.partition("@")
            if scheme == "https" or not _is_user(user):
                return None
        host, colon, digits = authority.partition(":")
        if colon:
            if (scheme == "https" or not digits or len(digits) > 5 or not _only(digits, DIGITS) or
                digits[0] == "0" or int(digits) > 65535):
                return None
            port = int(digits)
    else:
        if "://" in remote:
            return None
        authority, colon, path = remote.partition(":")
        if colon != ":" or path.startswith("/"):
            return None
        host = authority
        if "@" in authority:
            user, _, host = authority.partition("@")
            if not _is_user(user):
                return None
    repository = _repository(path)
    if not is_git_host(host) or repository == None:
        return None
    return {"scheme": scheme, "user": user, "host": host, "port": port, "repository": repository}

def git_remote(config, remote):
    """Where a repository's configured remote is: ({host, repository, target}, None), the host on the closed list and
    the remote's own user and port, when it names them, the list's; or (None, why). The host comes from here, from
    the remote the server holds for the repository: never from what the walled side says."""
    parts = split_remote(remote)
    if parts == None:
        return None, ("The remote is not one this reads: git@host:owner/name.git, ssh://git@host/owner/name.git or " +
                      "https://github.com/owner/name, with or without .git.")
    target, err = git_target(config, parts["host"])
    if err:
        return None, err
    if parts["scheme"] == "https" and parts["host"] != GITHUB:
        return None, parts["host"] + " is reached by ssh: spell the remote " + target["user"] + "@" + parts["host"] + ":owner/name.git."
    if parts["scheme"] != "https":
        if parts["user"] and parts["user"] != target["user"]:
            return None, parts["host"] + " is reached as " + target["user"] + ", not " + parts["user"] + "."
        if parts["port"] and parts["port"] != target["port"]:
            return None, parts["host"] + " is reached on port " + str(target["port"]) + ", not " + str(parts["port"]) + "."
    return {"host": parts["host"], "repository": parts["repository"], "target": target}, None
