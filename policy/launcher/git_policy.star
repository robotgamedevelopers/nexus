"""The launcher's closed list of Git routes, validated before the driver sees any flag.

The server reads the same profile in rules/server/git_hosts.star. Both readers
answer tests/policy/git_host_cases.json. The launcher also selects the AI's own
alias and extra routes. Only the host serializes the final argument records.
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

def is_git_user(s):
    # The login git's ssh uses on the host: [a-z_][a-z0-9_-]{0,31}
    return (type(s) == "string" and len(s) >= 1 and len(s) <= 32 and s[0] in LOWER + "_" and
            _only(s, LOWER + DIGITS + "_-"))

def _is_ai(s):
    return type(s) == "string" and len(s) >= 1 and len(s) <= 64 and s[0] in ALNUM and _only(s, ALNUM + "._-")

# The most repositories one AI's extra route on one host lists.
REPOS_MAX = 256

def is_git_repo_pattern(s):
    # One entry of an extra route's list: "owner/name" or "owner/*": the owner and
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
            return None, "config.json: " + KEY + ": " + py_repr(host) + " is not a host name (lower case letters, digits, '.' and '-')"
        if host == GITHUB:
            return None, place + " is built in (user git, port 22, its key known as github.com) and cannot be redefined"
        entry = listed[host]
        if type(entry) != "dict":
            return None, place + " must be an object of user, port, host_key and aliases"
        for key in entry:
            if key not in ("user", "port", "host_key", "aliases", "repos"):
                return None, place + ": unknown field " + py_repr(key) + " (it may hold user, port, host_key, aliases, repos)"
        if not is_git_user(entry.get("user")):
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
                return None, place + ".aliases: " + py_repr(ai) + ": " + py_repr(alias) + " is not an AI's name and its ssh alias"
            if alias in owner:
                return None, (place + ".aliases gives " + py_repr(alias) + " to " + owner[alias] + " and " + ai +
                              ": an AI's identity for a git host is its own, never shared")
            owner[alias] = ai
        repos = entry.get("repos", {})
        if type(repos) != "dict":
            return None, place + ".repos must be an object of AI name: a list of \"owner/name\" or \"owner/*\""
        for ai in repos:
            patterns = repos[ai]
            if not _is_ai(ai):
                return None, place + ".repos: " + py_repr(ai) + " is not an AI's name"
            if type(patterns) != "list" or len(patterns) < 1 or len(patterns) > REPOS_MAX:
                return None, (place + ".repos." + ai + " must be a list of 1 to " + str(REPOS_MAX) +
                              " repositories, each \"owner/name\" or \"owner/*\"")
            seen = {}
            for pattern in patterns:
                if not is_git_repo_pattern(pattern):
                    return None, (place + ".repos." + ai + ": " + py_repr(pattern) + " is not \"owner/name\" or " +
                                  "\"owner/*\" (letters, digits, '.', '_' and '-'; no '..', no .git at the end)")
                seen[pattern] = True
            # Match the launcher's order: report malformed patterns before duplicates.
            if len(seen) != len(patterns):
                return None, place + ".repos." + ai + " names one repository twice"
        out[host] = {"host": host, "address": host, "user": entry["user"], "port": port,
                     "host_key": entry["host_key"], "aliases": dict(aliases),
                     "repos": {ai: list(repos[ai]) for ai in repos}}
    return out, None

REPO_CHARS = ALNUM + "._-"

def git_repository(path):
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

def split_git_remote(remote):
    """A repository's remote as git spells it, taken apart: {scheme, user, host, port, repository}, port 0 when the
    remote names none; or None when it is no spelling this reads. The spellings: scp-like ([user@]host:owner/name),
    ssh:// (ssh://[user@]host[:port]/owner/name) and https:// (https://host/owner/name), each with or without .git."""
    if type(remote) != "string" or len(remote) > 1024:
        return None
    # Each parsed component is checked against an ASCII allow-list below.
    scheme, user, port = "scp", "", 0
    if remote.startswith("ssh://") or remote.startswith("https://"):
        scheme = "ssh" if remote.startswith("ssh://") else "https"
        rest = remote[len(scheme) + 3:]
        authority, slash, path = rest.partition("/")
        if slash != "/":
            return None
        if "@" in authority:
            user, _, authority = authority.partition("@")
            if scheme == "https" or not is_git_user(user):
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
            if not is_git_user(user):
                return None
    repository = git_repository(path)
    if not is_git_host(host) or repository == None:
        return None
    return {"scheme": scheme, "user": user, "host": host, "port": port, "repository": repository}

def _resolve(config, parts):
    host = parts["host"]
    if host == GITHUB:
        target = github_target()
    else:
        hosts, err = git_hosts(config)
        if err:
            return None, err
        if host not in hosts:
            return None, (host + " is not a git host this server reaches: the list is closed (github.com, and the hosts " +
                          "of " + KEY + " in the server profile's config.json).")
        target = hosts[host]
    if parts["scheme"] == "https" and parts["host"] != GITHUB:
        return None, parts["host"] + " is reached by ssh: spell the remote " + target["user"] + "@" + parts["host"] + ":owner/name.git."
    if parts["scheme"] != "https":
        if parts["user"] and parts["user"] != target["user"]:
            return None, parts["host"] + " is reached as " + target["user"] + ", not " + parts["user"] + "."
        if parts["port"] and parts["port"] != target["port"]:
            return None, parts["host"] + " is reached on port " + str(target["port"]) + ", not " + str(parts["port"]) + "."
    return target, None

def git_repo_matches(pattern, repository):
    owner, _, name = pattern.partition("/")
    if name == "*":
        return repository.partition("/")[0] == owner and repository.count("/") == 1
    return repository == pattern

def git_remote(config, remote):
    parts = split_git_remote(remote)
    if parts == None:
        return None, ("The remote is not one this reads: git@host:owner/name.git, ssh://git@host/owner/name.git or " +
                      "https://github.com/owner/name, with or without .git.")
    entry, err = _resolve(config, parts)
    if err:
        return None, err
    target = {k: entry[k] for k in ("host", "address", "user", "port", "host_key")}
    return {"host": parts["host"], "repository": parts["repository"], "target": target}, None

def _route(entry, alias):
    return {"host": entry["host"], "user": entry["user"], "port": entry["port"],
            "host_key": entry["host_key"], "alias": alias}

def _missing(ai, host):
    return (ai + " has no ssh alias of its own for " + host + ": add \"" + ai + "\": \"<alias>\" to " +
            KEY + "." + host + ".aliases in the server profile's config.json")

def git_route(config, ai, remote):
    """GitHub already has a built-in grant. Only listed hosts take this route."""
    parts = split_git_remote(remote)
    if parts == None or parts["host"] == GITHUB:
        return None, None
    entry, err = _resolve(config, parts)
    if err:
        return None, err
    alias = entry["aliases"].get(ai)
    if not alias:
        return None, (_missing(ai, parts["host"]) + " (an alias whose key is that AI's alone; never the " +
                      "person's login, never another AI's)")
    route = _route(entry, alias)
    route["repository"] = parts["repository"]
    return route, None

def git_extra_routes(config, ai):
    listed, err = git_hosts(config)
    if err:
        return [], [err]
    routes, refusals = [], []
    for host in sorted(listed):
        entry = listed[host]
        patterns = entry["repos"].get(ai)
        if not patterns:
            continue
        alias = entry["aliases"].get(ai)
        if not alias:
            refusals.append(_missing(ai, host) + ", or take " + ai + " out of " + KEY + "." + host + ".repos")
            continue
        route = _route(entry, alias)
        route["repositories"] = patterns
        routes.append(route)
    return routes, refusals

def git_host_flags(config, ai, remote):
    """The home route comes first, then extra routes in host name order."""
    route, refusal = git_route(config, ai, remote)
    routes, refusals = git_extra_routes(config, ai)
    values = [route] if route else []
    said = ["no git grant for " + ai + "'s home: " + refusal] if refusal else []
    return values + routes, said + ["no extra git route for " + ai + ": " + why for why in refusals]
