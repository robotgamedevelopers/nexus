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

models/Credentials.tla is the model of the decision (for_github, for_ssh); tests/server/credentials_walk.cpp drives
this module through the server's own call (decideCredential) and CredentialsTrace.tla checks its traces.
"""

FILE = "credentials.json"
REFUSED = "CREDENTIALS REFUSED"

_UPPER = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
_LOWER = "abcdefghijklmnopqrstuvwxyz"
_DIGITS = "0123456789"
_ALNUM = _UPPER + _LOWER + _DIGITS
_GLOB = "*?["

# ---------------------------------------------------------------------------------------------------------------------
# Names. Each is a charset test (one lstrip) and a length: what the Go draft's regular expressions said.

def _str(s):
    return type(s) == "string"

def _only(s, chars):
    return s.lstrip(chars) == ""

def _is_name(s):
    # A login's, an identity's or an AI's name: [A-Za-z0-9][A-Za-z0-9._-]{0,63}
    return _str(s) and len(s) >= 1 and len(s) <= 64 and s[0] in _ALNUM and _only(s, _ALNUM + "._-")

def _is_secret(s):
    # A nova-secrets key's name: [A-Za-z_][A-Za-z0-9_]{0,127}
    return _str(s) and len(s) >= 1 and len(s) <= 128 and s[0] in _UPPER + _LOWER + "_" and _only(s, _ALNUM + "_")

def _is_account(s):
    # A GitHub login (or a repository's owner): [A-Za-z0-9][A-Za-z0-9-]{0,38}
    return _str(s) and len(s) >= 1 and len(s) <= 39 and s[0] in _ALNUM and _only(s, _ALNUM + "-")

def _is_user(s):
    # The user an ssh key logs in as: [a-z_][a-z0-9_-]{0,31}
    return _str(s) and len(s) >= 1 and len(s) <= 32 and s[0] in _LOWER + "_" and _only(s, _LOWER + _DIGITS + "_-")

def _is_repo_part(s):
    return len(s) >= 1 and len(s) <= 100 and _only(s, _ALNUM + "._-")

def _is_repo(s):
    # owner/name
    if not _str(s):
        return False
    parts = s.split("/")
    return len(parts) == 2 and _is_account(parts[0]) and _is_repo_part(parts[1])

def _is_repo_pattern(s):
    # owner/name, owner/* or *
    if s == "*":
        return True
    parts = s.split("/")
    return len(parts) == 2 and _is_account(parts[0]) and (parts[1] == "*" or _is_repo_part(parts[1]))

def _is_host(s):
    # A host as a call names it: [A-Za-z0-9][A-Za-z0-9.-]{0,252}; never an option ("-oProxyCommand=...").
    return _str(s) and len(s) >= 1 and len(s) <= 253 and s[0] in _ALNUM and _only(s, _ALNUM + ".-")

def _is_email(s):
    # A mailbox address (<local>@<domain>): single @, safe printable characters, no CR/LF/angle/comma/quotes.
    if not _str(s) or len(s) < 3 or len(s) > 254:
        return False
    parts = s.split("@")
    if len(parts) != 2:
        return False
    local, dom = parts[0], parts[1]
    if not local or len(local) > 64 or not _only(local, _ALNUM + "._+-"):
        return False
    if local[0] == "." or local[-1] == "." or ".." in local:
        return False
    return _is_host(dom) and "." in dom and dom[0] != "." and dom[-1] != "." and ".." not in dom

def _is_port(v):
    return type(v) == "int" and v >= 1 and v <= 65535

_DEFAULT_BSKY_PDS = "https://bsky.social"

def _is_bsky_handle(s):
    # A Bluesky handle (domain labels) or DID (did:<method>:<id>).
    if not _str(s) or len(s) < 3 or len(s) > 253:
        return False
    if s.startswith("did:"):
        parts = s.split(":")
        if len(parts) < 3 or not parts[1] or not _only(parts[1], _LOWER + _DIGITS):
            return False
        rest = s[4 + len(parts[1]) + 1:]
        return len(rest) >= 1 and _only(rest, _ALNUM + "._-:%")
    if "." not in s or not _only(s, _ALNUM + ".-"):
        return False
    labels = s.split(".")
    for lbl in labels:
        if len(lbl) < 1 or len(lbl) > 63 or lbl[0] not in _ALNUM or lbl[-1] not in _ALNUM:
            return False
    return not _only(labels[-1], _DIGITS)

def _is_bsky_pds(s):
    # HTTPS PDS URL (https://host[:port]) or loopback HTTP (http://127.0.0.1:<port>) for offline tests.
    if not _str(s) or len(s) < 9 or len(s) > 256 or not _only(s, _ALNUM + ".:/-"):
        return False
    if s.startswith("https://"):
        rest = s[8:]
        if not rest or "/" in rest:
            return False
        parts = rest.split(":")
        if len(parts) > 2 or not parts[0] or parts[0][0] not in _ALNUM or parts[0][-1] not in _ALNUM:
            return False
        if not _only(parts[0], _ALNUM + ".-"):
            return False
        if len(parts) == 2:
            p = parts[1]
            return len(p) >= 1 and len(p) <= 5 and _only(p, _DIGITS) and p[0] != "0" and int(p) <= 65535
        return True
    if s.startswith("http://127.0.0.1:"):
        p = s[17:]
        return len(p) >= 1 and len(p) <= 5 and _only(p, _DIGITS) and p[0] != "0" and int(p) <= 65535
    return False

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
    return (_str(s) and len(s) >= 1 and len(s) <= 253 and _only(s, _ALNUM + "*?.-[]") and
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

def _where(path):
    return FILE + ": " + path

def _fields(obj, allowed, path):
    """An error for an object that is not one, holds an unknown field or a null; else None."""
    if type(obj) != "dict":
        return _where(path) + " must be an object"
    for key in obj:
        if key not in allowed:
            return _where(path) + ": unknown field " + repr(key) + " (it may hold " + ", ".join(allowed) + ")"
        if obj[key] == None:
            return _where(path + "." + key) + " is null; leave the field out instead"
    return None

def _strings(value):
    if type(value) != "list":
        return False
    for v in value:
        if not _str(v):
            return False
    return True

def _check_hosts(hosts, path):
    if not _strings(hosts):
        return _where(path) + " must be a list of host names or patterns"
    for h in hosts:
        if not _is_host_pattern(h):
            return _where(path) + ": " + repr(h) + " is not a host name or pattern"
    return None

def _check_entry(c, e, path, allow_per_ai=False):
    allowed = ["github", "ssh", "repos", "hosts"] + (["bsky", "mail"] if allow_per_ai else [])
    err = _fields(e, allowed, path)
    if err:
        return err
    if "github" in e:
        g = e["github"]
        if not _str(g):
            return _where(path + ".github") + " must be a login's name (one login per AI, never per repository)"
        if g not in c["logins"]:
            return _where(path + ".github") + " names " + repr(g) + ", which logins does not define"
    if "ssh" in e:
        if not _strings(e["ssh"]):
            return _where(path + ".ssh") + " must be a list of identities' names"
        for s in e["ssh"]:
            if s not in c["identities"]:
                return _where(path + ".ssh") + " names " + repr(s) + ", which identities does not define"
    if "mail" in e:
        m = e["mail"]
        if not _str(m):
            return _where(path + ".mail") + " must be a Mox mailbox entry name (one per AI)"
        if m not in c["mail"]:
            return _where(path + ".mail") + " names " + repr(m) + ", which mail does not define"
    if "bsky" in e:
        b = e["bsky"]
        if not _str(b):
            return _where(path + ".bsky") + " must be a Bluesky entry name (one per AI)"
        if b not in c["bsky"]:
            return _where(path + ".bsky") + " names " + repr(b) + ", which bsky does not define"
    if "repos" in e:
        repos = e["repos"]
        if type(repos) != "dict":
            return _where(path + ".repos") + " must be an object of repository: level"
        for r in repos:
            level = repos[r]
            if not _is_repo_pattern(r) or (level != "read" and level != "write"):
                return (_where(path + ".repos") + ": " + repr(r) + ": " + repr(level) +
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
    err = _fields(file, ["logins", "identities", "bsky", "mail", "default", "ais"], "the file")
    if err:
        return None, err
    c = {"logins": file.get("logins", {}), "identities": file.get("identities", {}),
         "bsky": file.get("bsky", {}), "mail": file.get("mail", {}),
         "default": file.get("default", {}), "ais": file.get("ais", {})}
    for key in ["logins", "identities", "bsky", "mail", "ais"]:
        if type(c[key]) != "dict":
            return None, _where(key) + " must be an object of names"
    for n in c["logins"]:
        l = c["logins"][n]
        if (not _is_name(n) or _fields(l, ["account", "secret"], "logins." + n) != None or
            not _is_account(l.get("account")) or not _is_secret(l.get("secret"))):
            return None, (_where("logins.") + n + " needs a name, \"account\" (the GitHub login) and \"secret\" " +
                          "(a nova-secrets key name)")
    for n in c["identities"]:
        i = c["identities"][n]
        if (not _is_name(n) or _fields(i, ["secret", "user", "hosts"], "identities." + n) != None or
            not _is_secret(i.get("secret")) or not _is_user(i.get("user")) or not _strings(i.get("hosts")) or
            not i["hosts"]):
            return None, (_where("identities.") + n + " needs a name, \"secret\" (a nova-secrets key name), " +
                          "\"user\" and \"hosts\"")
        err = _check_hosts(i["hosts"], "identities." + n + ".hosts")
        if err:
            return None, err
    seen_mail_secrets = {}
    seen_mail_addrs = {}
    for n in c["mail"]:
        m = c["mail"][n]
        if not _is_name(n):
            return None, _where("mail.") + n + " needs a valid entry name"
        err = _fields(m, ["address", "secret", "host", "imap_port", "smtp_port", "tls"], "mail." + n)
        if err:
            return None, err
        addr = m.get("address")
        if not _is_email(addr):
            return None, _where("mail." + n + ".address") + " must be an email address"
        sec = m.get("secret")
        if not _is_secret(sec) or not sec.startswith("MOX_"):
            return None, _where("mail." + n + ".secret") + " must be a nova-secrets key name starting with MOX_"
        host = m.get("host")
        if not _is_host(host):
            return None, _where("mail." + n + ".host") + " must be a mail server host name"
        if "imap_port" in m and not _is_port(m["imap_port"]):
            return None, _where("mail." + n + ".imap_port") + " must be a TCP port from 1 to 65535"
        if "smtp_port" in m and not _is_port(m["smtp_port"]):
            return None, _where("mail." + n + ".smtp_port") + " must be a TCP port from 1 to 65535"
        if "tls" in m:
            if type(m["tls"]) != "bool":
                return None, _where("mail." + n + ".tls") + " must be true or false"
            if not m["tls"] and host != "127.0.0.1":
                return None, _where("mail." + n + ".tls") + " may be false only for 127.0.0.1 (tests)"
        norm_addr = addr.lower()
        if norm_addr in seen_mail_addrs:
            return None, (_where("mail." + n + ".address") + " shares address " + addr + " with mail." +
                          seen_mail_addrs[norm_addr] + "; each AI must have its own Mox mailbox")
        if sec in seen_mail_secrets:
            return None, (_where("mail." + n + ".secret") + " shares secret " + sec + " with mail." +
                          seen_mail_secrets[sec] + "; each AI must have its own Mox secret")
        seen_mail_addrs[norm_addr] = n
        seen_mail_secrets[sec] = n
    seen_bsky_secrets = {}
    for n in c["bsky"]:
        b = c["bsky"][n]
        if not _is_name(n):
            return None, _where("bsky.") + n + " needs a valid entry name"
        err = _fields(b, ["handle", "secret", "pds"], "bsky." + n)
        if err:
            return None, err
        if not _is_bsky_handle(b.get("handle")):
            return None, _where("bsky." + n + ".handle") + " must be a Bluesky handle or DID"
        sec = b.get("secret")
        if not _is_secret(sec) or not sec.startswith("BSKY_"):
            return None, _where("bsky." + n + ".secret") + " must be a nova-secrets key name starting with BSKY_"
        if "pds" in b and not _is_bsky_pds(b["pds"]):
            return None, _where("bsky." + n + ".pds") + " must be an https:// PDS URL or http://127.0.0.1:<port>"
        if sec in seen_bsky_secrets:
            return None, (_where("bsky." + n + ".secret") + " shares secret " + sec + " with bsky." +
                          seen_bsky_secrets[sec] + "; each AI must have its own Bluesky secret")
        seen_bsky_secrets[sec] = n
    if type(c["default"]) == "dict" and "mail" in c["default"]:
        return None, _where("default.mail") + " is not allowed: each AI must have its own Mox mailbox in ais.<ai>.mail"
    if type(c["default"]) == "dict" and "bsky" in c["default"]:
        return None, _where("default.bsky") + " is not allowed: each AI must have its own Bluesky account in ais.<ai>.bsky"
    err = _check_entry(c, c["default"], "default", False)
    if err:
        return None, err
    used_mail_entries = {}
    used_mail_secrets = {}
    used_mail_addrs = {}
    used_bsky_entries = {}
    used_bsky_secrets = {}
    for ai in c["ais"]:
        if not _is_name(ai):
            return None, _where("ais") + ": " + repr(ai) + " is not an AI's name"
        err = _check_entry(c, c["ais"][ai], "ais." + ai, True)
        if err:
            return None, err
        mn = c["ais"][ai].get("mail", "")
        if mn:
            if mn in used_mail_entries:
                return None, (_where("ais." + ai + ".mail") + " shares Mox mailbox " + repr(mn) + " with " +
                              used_mail_entries[mn] + "; each AI must have its own Mox mailbox")
            sec = c["mail"][mn]["secret"]
            addr = c["mail"][mn]["address"].lower()
            if sec in used_mail_secrets:
                return None, (_where("ais." + ai + ".mail") + " shares secret " + sec + " with " +
                              used_mail_secrets[sec] + "; each AI must have its own Mox secret")
            if addr in used_mail_addrs:
                return None, (_where("ais." + ai + ".mail") + " shares address " + c["mail"][mn]["address"] +
                              " with " + used_mail_addrs[addr] + "; each AI must have its own Mox mailbox")
            used_mail_entries[mn] = ai
            used_mail_secrets[sec] = ai
            used_mail_addrs[addr] = ai
        bn = c["ais"][ai].get("bsky", "")
        if bn:
            if bn in used_bsky_entries:
                return None, (_where("ais." + ai + ".bsky") + " shares Bluesky entry " + repr(bn) + " with " +
                              used_bsky_entries[bn] + "; each AI must have its own Bluesky credential")
            sec = c["bsky"][bn]["secret"]
            if sec in used_bsky_secrets:
                return None, (_where("ais." + ai + ".bsky") + " shares secret " + sec + " with " +
                              used_bsky_secrets[sec] + "; each AI must have its own Bluesky secret")
            used_bsky_entries[bn] = ai
            used_bsky_secrets[sec] = ai
    return c, None

# ---------------------------------------------------------------------------------------------------------------------
# The decision. A choice is {kind, name, account, secret, from}: names only. A refusal is {outcome, why}.

def _ran(kind, name, account, secret, level):
    return {"outcome": "ran", "kind": kind, "name": name, "account": account, "secret": secret, "from": level}

def _refused(kind, why):
    return {"outcome": kind, "why": REFUSED + ": " + why}

def _no_grant(why):
    return _refused("refused-grant", why)

def _way_out(how, what):
    """The end of every capability refusal: who grants it, how, and how to ask. The words are defined once, in
    tests/policy/refusal_cases.json, and said the same by tools/capabilities (WayOut) and src/accounts/way_out.h."""
    return ("the person, or the AI marked admin in ais.json, grants it by " + how + "; ask for it with nexus_bus_send " +
            "to the admin AI, or ask the person in your tab, naming " + what + " and what you need it for")

def _no_credential(why):
    return _refused("refused-credential", why)

def choice_text(ch):
    """A credential as the log line and show print it: names only."""
    if ch["kind"] == "ssh":
        return "ssh=" + ch["name"] + " user=" + ch["account"] + " key=" + ch["secret"] + " from=" + ch["from"]
    if ch["kind"] == "mail":
        return ("mail=" + ch["name"] + " address=" + ch["account"] + " key=" + ch["secret"] +
                " host=" + ch["host"] + " from=" + ch["from"])
    if ch["kind"] == "bsky":
        return ("bsky=" + ch["name"] + " handle=" + ch["account"] + " key=" + ch["secret"] +
                " pds=" + ch.get("pds", _DEFAULT_BSKY_PDS) + " from=" + ch["from"])
    return "github=" + ch["name"] + " account=" + ch["account"] + " key=" + ch["secret"] + " from=" + ch["from"]

def _own(c, ai):
    return c["ais"].get(ai, {})

def github(c, ai):
    """The login ai's GitHub work runs on: its own, else the default's, else a refusal naming what to add."""
    for e, level in [(_own(c, ai), "ai"), (c["default"], "default")]:
        n = e.get("github", "")
        if n:
            l = c["logins"][n]
            return _ran("github", n, l["account"], l["secret"], level)
    return _no_credential("no GitHub login for " + ai + ": set ais." + ai + ".github or default.github in " +
                          "nexus-config/" + FILE)

def ssh(c, ai, host):
    """The identity ai's ssh to host runs on: the first of its own that is for host, else the first of the
    default's, else a refusal naming what to add."""
    if not _is_host(host):
        return _no_grant(repr(host) + " is not a host name")
    for e, level in [(_own(c, ai), "ai"), (c["default"], "default")]:
        for n in e.get("ssh", []):
            i = c["identities"][n]
            if _host_matches(i["hosts"], host):
                return _ran("ssh", n, i["user"], i["secret"], level)
    return _no_credential("no ssh identity for " + ai + " is for " + host + ": name one whose hosts match in ais." +
                          ai + ".ssh or default.ssh in nexus-config/" + FILE)

def _repos(c, ai):
    e = _own(c, ai)
    if "repos" in e:
        return e["repos"], "ais." + ai + ".repos"
    return c["default"].get("repos", None), "default.repos"

def _hosts(c, ai):
    e = _own(c, ai)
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
        return _no_grant(repr(repo) + " is not a repository (owner/name)")
    have = level(c, ai, admin, repo)
    if have == "write" or (have == "read" and not write):
        return None
    _, where = _repos(c, ai)
    want = "write" if write else "read"
    return _no_grant(ai + " may not " + want + " " + repo + "; " +
                     _way_out("adding \"" + repo + "\": \"" + want + "\" to " + where + " in nexus-config/" + FILE,
                              want + " access to " + repo))

def host_grant(c, ai, admin, host):
    """None when ai may reach host, else the refusal naming the grant to add. The admin AI may reach every host."""
    if not _is_host(host):
        return _no_grant(repr(host) + " is not a host name")
    grants, where = _hosts(c, ai)
    if admin or _host_matches(grants or [], host):
        return None
    return _no_grant(ai + " may not reach " + host + "; " +
                     _way_out("adding \"" + host + "\" to " + where + " in nexus-config/" + FILE, "ssh to " + host))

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

def for_mail(c, ai):
    """The AI's own Mox mailbox from ais.<ai>.mail: never from default, never from another AI."""
    if not _is_name(ai):
        return _no_credential("no Mox mailbox for an unnamed AI")
    n = _own(c, ai).get("mail", "")
    if n:
        m = c["mail"][n]
        ans = _ran("mail", n, m["address"], m["secret"], "ai")
        ans["host"] = m["host"]
        ans["imap_port"] = str(m.get("imap_port", 993))
        ans["smtp_port"] = str(m.get("smtp_port", 587))
        ans["tls"] = "true" if m.get("tls", True) else "false"
        return ans
    return _no_credential(
        "no Mox mailbox for " + ai + "; " +
        _way_out("adding \"mail\" and ais." + ai + ".mail in nexus-config/" + FILE +
                 " and setting its MOX_ password in nova-secrets seat nexus-server",
                 "a Mox mailbox for " + ai))

def for_bsky(c, ai):
    """The AI's own Bluesky credential from ais.<ai>.bsky: never from default, never from another AI."""
    if not _is_name(ai):
        return _no_credential("no Bluesky credential for an unnamed AI")
    n = _own(c, ai).get("bsky", "")
    if n:
        b = c["bsky"][n]
        ans = _ran("bsky", n, b["handle"], b["secret"], "ai")
        ans["pds"] = b.get("pds", _DEFAULT_BSKY_PDS)
        return ans
    return _no_credential(
        "no Bluesky credential for " + ai + "; " +
        _way_out("adding \"bsky\" and ais." + ai + ".bsky in nexus-config/" + FILE +
                 " and setting its BSKY_ app password in nova-secrets seat nexus-server",
                 "a Bluesky credential for " + ai))

def _field(s):
    s = str(s)
    if s and _only(s, _ALNUM + "._-/:@*"):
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
        for e, level in [(_own(c, ai), "ai"), (c["default"], "default")]:
            for n in e.get("ssh", []):
                if n not in seen:
                    seen[n] = True
                    i = c["identities"][n]
                    out.append("  ssh=" + n + " user=" + i["user"] + " key=" + i["secret"] + " from=" + level +
                               " for " + " ".join(i["hosts"]))
        if not seen:
            out.append("  ssh: no identity: name one in ais." + ai + ".ssh or default.ssh")
        if _own(c, ai).get("mail", ""):
            out.append("  " + choice_text(for_mail(c, ai)))
        if _own(c, ai).get("bsky", ""):
            out.append("  " + choice_text(for_bsky(c, ai)))
        if admin:
            out.append("  repos: every repository, write (admin)")
            out.append("  hosts: every host (admin)")
            continue
        grants, where = _repos(c, ai)
        if not grants:
            out.append("  repos: none (" + where + ")")
        else:
            out.append("  repos: " + ", ".join(sorted([r + " " + grants[r] for r in grants])) + " (" + where + ")")
        hosts, where = _hosts(c, ai)
        if not hosts:
            out.append("  hosts: none (" + where + ")")
        else:
            out.append("  hosts: " + " ".join(hosts) + " (" + where + ")")
    return "\n".join(out) + "\n" if out else ""

# ---------------------------------------------------------------------------------------------------------------------
# The server's event.

def credentials(context):
    """context: op ("github", "ssh" or "show"), file (credentials.json parsed, or None), and for a call ai, admin,
    target (owner/name, or a host) and write; for show, ais ({name: admin}). A call answers the decision and its log
    line; a file that does not parse is refused whole ("refused-config"), naming the place. Show answers {text}."""
    op = context["op"]
    c, err = parse(context.get("file"))
    if op == "show":
        if err:
            return {"text": REFUSED + ": " + err + "\n"}
        return {"text": show(c, context.get("ais", {}))}
    ai = context["ai"]
    target = context["target"]
    if err:
        answer = _refused("refused-config", err)
    elif op == "github":
        answer = for_github(c, ai, context.get("admin", False), target, context.get("write", False))
    elif op == "ssh":
        answer = for_ssh(c, ai, context.get("admin", False), target)
    elif op == "mail":
        answer = for_mail(c, ai)
    elif op == "bsky":
        answer = for_bsky(c, ai)
    else:
        fail("credentials: no operation named " + repr(op) + " (github, ssh, bsky, mail or show)")
    answer["line"] = log_line(op, ai, target, answer)
    return answer
