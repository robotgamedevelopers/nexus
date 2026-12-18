"""nexus's server-side driver_start policy hook. Run with python -I -m nexus_policy."""
import argparse
import errno
import io
import json
import os
from pathlib import Path
import re
import resource
import select
import signal
import stat
import subprocess
import sys
import tempfile
import time

from ai_identity import (WRITERS_VARIABLE, HomeUnreadable, bus_grants, bus_roster, directory_refusal, git_identity_env,
                         resolve, write_grants)
import nova_steer
from ai_login import AI_LOGINS_NEVER, AI_LOGINS_SUDO_ONLY, ai_shell_login_refusal

# The broker refuses a non-admin shell on these (drivers/rpc/nexus_rpc/broker_tools.py). Bound here so
# `python -m nexus_policy` exposes the same rule the driver loads from ai_login.py.
AI_SHELL_LOGINS = (AI_LOGINS_NEVER, AI_LOGINS_SUDO_ONLY, ai_shell_login_refusal)

import starlark


MAX_SOURCE = 64 * 1024
EFFORTS = ("low", "medium", "high", "xhigh", "max")
PRIMARY_CONTEXT = "You are chatting with the user in nexus. Help with the requests they make in this conversation."
# The project's AGENTS.md, appended to every AI's startup context by the launcher (project_agents), between these two
# lines. Every harness takes the startup context once per conversation, so the block reaches each AI once.
PROJECT_AGENTS_BEGIN = "<<< nexus: the project's AGENTS.md >>>"
PROJECT_AGENTS_END = "<<< nexus: end of the project's AGENTS.md >>>"
# The most of AGENTS.md given whole, and the room a startup context keeps for what the launcher and driver add after it.
MAX_PROJECT_AGENTS = 128 * 1024
MAX_STARTUP_CONTEXT = 256 * 1024
STARTUP_MARGIN = 8 * 1024


def raise_open_file_limit():
    """Set the descriptor budget inherited by the driver and its tools, within the existing host limits."""
    soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    target = 256 * 1024
    if soft == resource.RLIM_INFINITY or soft >= target:
        return
    if hard != resource.RLIM_INFINITY:
        target = min(target, hard)
    if sys.platform == "darwin":
        # An unlimited hard rlimit on macOS still obeys kern.maxfilesperproc.
        ceiling = subprocess.check_output(["/usr/sbin/sysctl", "-n", "kern.maxfilesperproc"], text=True)
        target = min(target, int(ceiling))
    if soft < target:
        resource.setrlimit(resource.RLIMIT_NOFILE, (target, hard))


def exec_with_context(program, arguments, flag, instructions):
    if any(arg.partition("=")[0] in ("--primary-context-fd", "--startup-context-fd") for arg in arguments):
        raise ValueError("the nexus launcher supplies the startup descriptor")
    for var in ("SSH_AUTH_SOCK", "SSH_AGENT_PID"):
        os.environ.pop(var, None)
    # Inside Nexus the nexus MCP tools replace the nova-* commands: the table in the instructions, the stand-ins on the PATH.
    nova_steer.steer_environment(os.environ)
    instructions = instructions.rstrip("\n") + "\n\n" + nova_steer.instructions()
    with tempfile.TemporaryFile() as descriptor:
        descriptor.write(instructions.encode("utf-8"))
        descriptor.seek(0)
        os.set_inheritable(descriptor.fileno(), True)
        os.execv(program, [program, *arguments, flag, str(descriptor.fileno())])


def project_agents(project, room):
    """The block that gives the AI the AGENTS.md of its project directory, or "" when there is none. The directory is
    the AI's own, so the file is opened where it is, never through a link, and must be a regular file with one link;
    one that cannot be given whole (past MAX_PROJECT_AGENTS or the `room` left in the context) is named, never cut."""
    if not project:
        return ""
    path = os.path.join(project, "AGENTS.md")
    try:
        directory = os.open(project, os.O_RDONLY | os.O_DIRECTORY)
    except OSError:
        return ""
    try:
        try:
            fd = os.open("AGENTS.md", os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW, dir_fd=directory)
        except FileNotFoundError:
            return ""
        except OSError as error:
            why = os.strerror(error.errno) if error.errno else str(error)
            note = f"{path} was not read ({why}): it must be a regular file, not a link."
            return f"\n\n{PROJECT_AGENTS_BEGIN}\n{note}\n{PROJECT_AGENTS_END}\n"
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            os.close(fd)
            note = f"{path} was not read: it must be a regular file with one link."
        else:
            with open(fd, "rb") as stream:
                data = stream.read(MAX_PROJECT_AGENTS + 1)
            try:
                text = data.decode("utf-8")
            except UnicodeDecodeError:
                text = None
            block = (f"\n\n{PROJECT_AGENTS_BEGIN}\nThe project's rules, from {path}:\n\n{text}\n"
                     f"{PROJECT_AGENTS_END}\n") if text is not None else ""
            if text is None:
                note = f"{path} was not read: it is not UTF-8 text."
            elif len(data) > MAX_PROJECT_AGENTS or len(block.encode()) > room:
                note = (f"{path} is too large to give here whole ({info.st_size} bytes): read it there, with your "
                        "file tools, before working in the project.")
            else:
                return block
    finally:
        os.close(directory)
    return f"\n\n{PROJECT_AGENTS_BEGIN}\n{note}\n{PROJECT_AGENTS_END}\n"

# The push guard (docs/security.md, "The push guard"): git hooks that refuse a push sending a commit an AI made under a
# guarded person's address. Installed in one well-known place, a directory or a link to one holding git-hooks/, and given
# to every AI's driver by this launcher, whatever its harness, so no AI is left without it.
PUSH_GUARD = ".nexus/server/push-guard"


# ---------------------------------------------------------------------------------------------------------------------
# The git hosts an AI's git reaches through its driver's grant: a closed list (docs/policy.md, "Git hosts").
#
# github.com is always on it, as it was when it was the only one (the github_ssh_alias grant in main, unchanged). Every
# other host is one the person names in this profile's config.json:
#
#   "git_hosts": {"git.example.net": {"user": "git", "port": 22, "host_key": "git.example.net",
#                                     "aliases": {"<ai>": "<that AI's own ssh alias for this host>"},
#                                     "repos": {"<ai>": ["<owner>/<name>", "<owner>/*"]}}}
#
# The launcher reads the host from the AI's own registry row (startup.repository, the remote the server holds for its
# home), never from anything the walled side says, and gives the driver one route: the host's address, user, port and
# the name its key is pinned under, the AI's own ssh alias for it, and the repository. An AI with no alias of its own
# for the host gets no grant: nothing falls back to the person's login or to another AI's alias, and no two AIs share
# one. `repos` gives an AI extra routes beside its home (git_extra_routes): on each host where it has an alias of its own
# and a list of repositories, one more route that reaches exactly the repositories listed, an "<owner>/*" every
# repository of that owner and no other; a `repos` that does not read refuses the whole list, as any other field does.
# The same list, in the same form, is read by the server rules (policy/rules/server/git_hosts.star); the cases
# both answer are tests/policy/git_host_cases.json. Pure functions: no files, no time, no network. A refusal is a
# value, (None, why), never an exception: it costs the AI its git grant and is logged, and never stops its driver.


GITHUB_HOST = "github.com"
GIT_HOSTS_KEY = "git_hosts"

_GIT_HOST = re.compile(r"[a-z0-9][a-z0-9.-]{0,252}")
_GIT_USER = re.compile(r"[a-z_][a-z0-9_-]{0,31}")
_GIT_AI = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}")
_GIT_OWNER = re.compile(r"[A-Za-z0-9][A-Za-z0-9_-]*")
_GIT_NAME = re.compile(r"[A-Za-z0-9._-]+")
# The most repositories one AI's extra route on one host lists: each is a word of the driver's argument.
GIT_REPOS_MAX = 256


def is_git_repo_pattern(text):
    """One entry of an extra route's list: "owner/name", exactly that repository, or "owner/*", every repository of
    that owner and no other. The owner and the name as a remote spells them (no "..", no "%", no "/" but the one, no
    ".git" at the end: the drivers take that off what is asked before matching); case is kept, and matching is exact."""
    if not isinstance(text, str) or len(text) > 512:
        return False
    owner, slash, name = text.partition("/")
    if slash != "/" or not _GIT_OWNER.fullmatch(owner):
        return False
    return name == "*" or (bool(_GIT_NAME.fullmatch(name)) and name != "." and ".." not in name
                           and not name.endswith(".git"))


def git_repo_matches(pattern, repository):
    """Whether an extra route's entry takes `repository` (owner/name, as parse_repository gives it): the same text, or
    for "owner/*" the same owner, compared exactly. Every reader matches this way (both drivers' grants)."""
    owner, _, name = pattern.partition("/")
    if name == "*":
        return repository.partition("/")[0] == owner and repository.count("/") == 1
    return repository == pattern


def is_git_host(text):
    """A host's name as the list and a remote spell it: lower case, never an option, never two spellings of one."""
    return isinstance(text, str) and bool(_GIT_HOST.fullmatch(text)) and ".." not in text


def _is_git_user(text):
    return isinstance(text, str) and bool(_GIT_USER.fullmatch(text))


def git_hosts(config):
    """(the configured hosts, None), each {host, address, user, port, host_key, aliases}, or (None, the error naming
    the place) when the list does not read. github.com is not among them: it is built in."""
    listed = config.get(GIT_HOSTS_KEY, {}) if isinstance(config, dict) else {}
    if not isinstance(listed, dict):
        return None, (f"config.json: {GIT_HOSTS_KEY} must be an object of host names")
    out = {}
    for host, entry in listed.items():
        place = f"config.json: {GIT_HOSTS_KEY}.{host}"
        if not is_git_host(host):
            return None, (f"config.json: {GIT_HOSTS_KEY}: {host!r} is not a host name (lower case letters, digits, '.' and '-')")
        if host == GITHUB_HOST:
            return None, (f"{place} is built in (user git, port 22, its key known as github.com) and cannot be redefined")
        if not isinstance(entry, dict):
            return None, (f"{place} must be an object of user, port, host_key and aliases")
        for key in entry:
            if key not in ("user", "port", "host_key", "aliases", "repos"):
                return None, (f"{place}: unknown field {key!r} (it may hold user, port, host_key, aliases, repos)")
        if not _is_git_user(entry.get("user")):
            return None, (f"{place}.user must be the login git's ssh uses there (as \"git\")")
        port = entry.get("port")
        if type(port) is not int or not 1 <= port <= 65535:
            return None, (f"{place}.port must be the host's ssh port, a whole number from 1 to 65535")
        if not is_git_host(entry.get("host_key")):
            return None, (f"{place}.host_key must be the name the host's key is pinned under in known_hosts")
        aliases = entry.get("aliases", {})
        if not isinstance(aliases, dict):
            return None, (f"{place}.aliases must be an object of AI name: that AI's own ssh alias")
        owner = {}
        for ai, alias in aliases.items():
            if not _GIT_AI.fullmatch(ai) or not is_git_host(alias):
                return None, (f"{place}.aliases: {ai!r}: {alias!r} is not an AI's name and its ssh alias")
            if alias in owner:
                return None, (f"{place}.aliases gives {alias!r} to {owner[alias]} and {ai}: an AI's identity for a "
                                 "git host is its own, never shared")
            owner[alias] = ai
        repos = entry.get("repos", {})
        if not isinstance(repos, dict):
            return None, (f"{place}.repos must be an object of AI name: a list of \"owner/name\" or \"owner/*\"")
        for ai, patterns in repos.items():
            if not _GIT_AI.fullmatch(ai):
                return None, (f"{place}.repos: {ai!r} is not an AI's name")
            if not isinstance(patterns, list) or not 1 <= len(patterns) <= GIT_REPOS_MAX:
                return None, (f"{place}.repos.{ai} must be a list of 1 to {GIT_REPOS_MAX} repositories, each "
                                 "\"owner/name\" or \"owner/*\"")
            for pattern in patterns:
                if not is_git_repo_pattern(pattern):
                    return None, (f"{place}.repos.{ai}: {pattern!r} is not \"owner/name\" or \"owner/*\" (letters, "
                                     "digits, '.', '_' and '-'; no '..', no .git at the end)")
            if len(set(patterns)) != len(patterns):
                return None, (f"{place}.repos.{ai} names one repository twice")
        out[host] = {"host": host, "address": host, "user": entry["user"], "port": port,
                     "host_key": entry["host_key"], "aliases": dict(aliases),
                     "repos": {ai: list(patterns) for ai, patterns in repos.items()}}
    return out, None


def _git_repository(path):
    """owner/name from a remote's path (owner/name or owner/name.git, one trailing '/'), or None."""
    path = path.removesuffix("/").removesuffix(".git")
    owner, slash, name = path.partition("/")
    if (slash != "/" or not _GIT_OWNER.fullmatch(owner) or not _GIT_NAME.fullmatch(name) or name == "." or ".." in name
            or len(path) > 512):
        return None
    return path


def split_git_remote(remote):
    """A repository's remote as git spells it, taken apart: {scheme, user, host, port, repository}, port 0 when the
    remote names none; None when it is no spelling this reads. The spellings: scp-like ([user@]host:owner/name),
    ssh:// (ssh://[user@]host[:port]/owner/name) and https:// (https://host/owner/name), each with or without .git."""
    if not isinstance(remote, str) or len(remote) > 1024 or any(c <= " " or c in "\\\x7f" for c in remote):
        return None
    scheme, user, port = "scp", "", 0
    if remote.startswith(("ssh://", "https://")):
        scheme = "ssh" if remote.startswith("ssh://") else "https"
        authority, slash, path = remote[len(scheme) + 3:].partition("/")
        if slash != "/":
            return None
        if "@" in authority:
            user, _, authority = authority.partition("@")
            if scheme == "https" or not _is_git_user(user):
                return None
        host, colon, digits = authority.partition(":")
        if colon:
            if scheme == "https" or not re.fullmatch(r"[1-9][0-9]{0,4}", digits) or int(digits) > 65535:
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
            if not _is_git_user(user):
                return None
    repository = _git_repository(path)
    if not is_git_host(host) or repository is None:
        return None
    return {"scheme": scheme, "user": user, "host": host, "port": port, "repository": repository}


def git_remote(config, remote):
    """Where a repository's configured remote is: ({host, repository, target}, None), the host on the closed list and
    the remote's own user and port, when it names them, the list's; (None, why) otherwise."""
    parts = split_git_remote(remote)
    if parts is None:
        return None, ("The remote is not one this reads: git@host:owner/name.git, ssh://git@host/owner/name.git or "
                         "https://github.com/owner/name, with or without .git.")
    host = parts["host"]
    if host == GITHUB_HOST:
        target = {"host": GITHUB_HOST, "address": GITHUB_HOST, "user": "git", "port": 22, "host_key": GITHUB_HOST}
    else:
        listed, why = git_hosts(config)
        if why:
            return None, why
        if host not in listed:
            return None, (f"{host} is not a git host this server reaches: the list is closed (github.com, and the "
                             f"hosts of {GIT_HOSTS_KEY} in the server profile's config.json).")
        target = {key: listed[host][key] for key in ("host", "address", "user", "port", "host_key")}
    if parts["scheme"] == "https" and host != GITHUB_HOST:
        return None, (f"{host} is reached by ssh: spell the remote {target['user']}@{host}:owner/name.git.")
    if parts["scheme"] != "https":
        if parts["user"] and parts["user"] != target["user"]:
            return None, (f"{host} is reached as {target['user']}, not {parts['user']}.")
        if parts["port"] and parts["port"] != target["port"]:
            return None, (f"{host} is reached on port {target['port']}, not {parts['port']}.")
    return {"host": host, "repository": parts["repository"], "target": target}, None


def git_route(config, ai, remote):
    """The route the launcher gives `ai`'s driver for its home's remote on a second git host: {host, user, port,
    host_key, alias, repository}, as (route, None). (None, None) when the remote is nothing this takes over: no remote,
    one this does not read, or github.com's (that grant is the launcher's own, as it always was). (None, why) when the
    remote names a host that is not on the list, or one for which the AI has no ssh alias of its own: then there is no
    grant, and never another's."""
    parts = split_git_remote(remote)
    if parts is None or parts["host"] == GITHUB_HOST:
        return None, None
    where, why = git_remote(config, remote)
    if why:
        return None, why
    host = where["host"]
    alias = git_hosts(config)[0][host]["aliases"].get(ai)
    if not alias:
        return None, (f"{ai} has no ssh alias of its own for {host}: add \"{ai}\": \"<alias>\" to {GIT_HOSTS_KEY}.{host}.aliases "
                         "in the server profile's config.json (an alias whose key is that AI's alone; never the "
                         "person's login, never another AI's)")
    target = where["target"]
    return {"host": host, "user": target["user"], "port": target["port"], "host_key": target["host_key"],
            "alias": alias, "repository": where["repository"]}, None


def git_extra_routes(config, ai):
    """The extra routes the launcher gives `ai`'s driver beside its home's, as (routes, refusals): one route on each
    listed host where `repos` names a list for `ai` and `aliases` an ssh alias of its own, {host, user, port, host_key,
    alias, repositories}, in the order of the hosts' names; for each host where it has a list and no alias of its own,
    a refusal saying what to add (never another AI's alias, never the person's login). A list that does not read gives
    no route at all and that one refusal: nothing falls back to a broader route. The home's route is git_route's alone."""
    listed, why = git_hosts(config)
    if why:
        return [], [why]
    routes, refusals = [], []
    for host in sorted(listed):
        patterns = listed[host]["repos"].get(ai)
        if not patterns:
            continue
        alias = listed[host]["aliases"].get(ai)
        if not alias:
            refusals.append(f"{ai} has no ssh alias of its own for {host}: add \"{ai}\": \"<alias>\" to "
                            f"{GIT_HOSTS_KEY}.{host}.aliases in the server profile's config.json, or take {ai} out of "
                            f"{GIT_HOSTS_KEY}.{host}.repos")
            continue
        entry = listed[host]
        routes.append({"host": host, "user": entry["user"], "port": entry["port"], "host_key": entry["host_key"],
                       "alias": alias, "repositories": list(patterns)})
    return routes, refusals


def git_host_flags(config, ai, remote):
    """Every --git-host value the launcher gives a walled AI's driver, in order, and the lines it writes to the server
    log for what it does not give: the home's route (git_route; none for a home on github.com, whose grant is its own)
    and then the extra routes (git_extra_routes). Each value is the route as JSON, keys sorted, no spaces. The trace
    walk of models/GitRoutes.tla (tests/policy/git_routes_walk.py) calls this, as the launcher does."""
    values, said = [], []
    route, refusal = git_route(config, ai, remote)
    if refusal:
        said.append(f"no git grant for {ai}'s home: {refusal}")
    if route:
        values.append(json.dumps(route, sort_keys=True, separators=(",", ":")))
    routes, refusals = git_extra_routes(config, ai)
    said += [f"no extra git route for {ai}: {why}" for why in refusals]
    values += [json.dumps(each, sort_keys=True, separators=(",", ":")) for each in routes]
    return values, said


# Deploy logins an AI reaches with nexus_ssh action login (docs/policy.md "Deploy logins"): a closed list in the server
# profile's config.json, beside git_hosts.
#
#   "ssh_logins": {"web": {"host": "web.example.ts.net", "host_key": "web.example.ts.net", "user": "web-deploy",
#                          "port": 22, "enabled": true, "ais": ["<ai>"]}}
#
# Each entry is a forced-command account on the far side: its authorized_keys runs a gate that takes only its own
# verbs, so the one command line the AI sends is all that runs. The launcher reads the list here, outside every wall, and
# gives an AI's driver one --ssh-login per enabled entry that lists that AI, tagged with the AI's name as the server
# started it (args.ai), never with anything the walled side says. The route names the AI's key and the known_hosts
# file, both derived from the AI's name and the server login's home alone (login_files), never from configuration: the
# person's ssh config takes no part (the driver runs ssh -F /dev/null). The driver derives them again and refuses a
# route that differs. root, nova and the server's own login are never a deploy login. The list is read strictly, as
# git_hosts is: an unknown field or a malformed value refuses every entry, with the place named in the server's log.
# Pure: no files, no time, no network.
SSH_LOGINS_KEY = "ssh_logins"
# Logins no entry may name: the machines' superuser, the fleet's admin login and (added by the caller) the login the
# server runs as, whose keys are the person's own.
RESERVED_LOGINS = frozenset({"root", "nova"})
_LOGIN_NAME = re.compile(r"[a-z0-9][a-z0-9-]{0,62}")
_LOGIN_FIELDS = frozenset({"host", "host_key", "user", "port", "enabled", "ais"})
# An AI's own key for its deploy logins, and the known_hosts its hosts are pinned in, under the server login's home
# (drivers/rpc/nexus_rpc/broker_tools.py login_files derives the same).
LOGIN_KEY_DIR = (".ssh", "nexus-git-mas")
LOGIN_KNOWN_HOSTS = (".ssh", "known_hosts")


def login_files(ai, home):
    """(key, known_hosts) of `ai`'s deploy logins under `home`, the server login's home as the kernel names it."""
    return str(Path(home).joinpath(*LOGIN_KEY_DIR, ai)), str(Path(home).joinpath(*LOGIN_KNOWN_HOSTS))


def ssh_logins(config, server_login):
    """(the entries, None), each {name, host, host_key, user, port, enabled, ais}, or (None, the error naming the
    place). `server_login` is the login nexus-server runs as: never a deploy login."""
    listed = config.get(SSH_LOGINS_KEY, {}) if isinstance(config, dict) else {}
    if not isinstance(listed, dict):
        return None, f"config.json: {SSH_LOGINS_KEY} must be an object of login names"
    reserved = RESERVED_LOGINS | ({server_login} if server_login else set())
    out = {}
    for name in sorted(listed):
        entry = listed[name]
        place = f"config.json: {SSH_LOGINS_KEY}.{name}"
        if not isinstance(name, str) or not _LOGIN_NAME.fullmatch(name):
            return None, f"config.json: {SSH_LOGINS_KEY}: {name!r} is not a name (lower case letters, digits and '-')"
        if not isinstance(entry, dict):
            return None, f"{place} must be an object of host, host_key, user, port, enabled and ais"
        for key in entry:
            if key not in _LOGIN_FIELDS:
                return None, f"{place}: unknown field {key!r} (it may hold {', '.join(sorted(_LOGIN_FIELDS))})"
        if not is_git_host(entry.get("host")):
            return None, f"{place}.host must be the machine's ssh name (lower case letters, digits, '.' and '-')"
        if not is_git_host(entry.get("host_key")):
            return None, f"{place}.host_key must be the name the machine's key is pinned under in known_hosts"
        user = entry.get("user")
        if not _is_git_user(user):
            return None, f"{place}.user must be the deploy login there (as \"web-deploy\")"
        if user in reserved:
            return None, (f"{place}.user {user!r} is never a deploy login: root, nova and the server's own login are "
                          "not reached this way")
        port = entry.get("port", 22)
        if type(port) is not int or not 1 <= port <= 65535:
            return None, f"{place}.port must be the machine's ssh port, a whole number from 1 to 65535"
        enabled = entry.get("enabled", False)
        if type(enabled) is not bool:
            return None, f"{place}.enabled must be true or false"
        ais = entry.get("ais", [])
        if (not isinstance(ais, list) or len(set(map(str, ais))) != len(ais)
                or not all(isinstance(ai, str) and _GIT_AI.fullmatch(ai) and ".." not in ai for ai in ais)):
            return None, f"{place}.ais must be a list of AI names, each once"
        out[name] = {"name": name, "host": entry["host"], "host_key": entry["host_key"], "user": user, "port": port,
                     "enabled": enabled, "ais": list(ais)}
    return out, None


def ssh_login_flags(config, ai, server_login, home):
    """Every --ssh-login value the launcher gives `ai`'s driver, and the lines it writes to the server's log for what
    it does not give. One route per enabled entry of ssh_logins that lists `ai`; each value is {ai, host, host_key,
    key, known_hosts, name, port, user} as JSON, keys sorted, no spaces, its key and known_hosts login_files'."""
    listed, why = ssh_logins(config, server_login)
    if why:
        return [], [f"no deploy login for {ai}: {why}"]
    values = []
    key, known_hosts = login_files(ai, home)
    for name in sorted(listed):
        entry = listed[name]
        if ai not in entry["ais"] or not entry["enabled"]:
            continue
        route = {"ai": ai, "host": entry["host"], "host_key": entry["host_key"], "key": key,
                 "known_hosts": known_hosts, "name": name, "port": entry["port"], "user": entry["user"]}
        values.append(json.dumps(route, sort_keys=True, separators=(",", ":")))
    return values, []


def server_login():
    """The login this launcher (and so nexus-server) runs as, by its uid: never a deploy login."""
    import pwd
    try:
        return pwd.getpwuid(os.getuid()).pw_name
    except KeyError:
        return ""


def server_home():
    """The server login's home as the kernel names it, from its uid (never HOME)."""
    import pwd
    return os.path.realpath(pwd.getpwuid(os.getuid()).pw_dir)


def names_ssh_login(arguments):
    """True if any argument is, or could be read by the rpc driver's parser as, --ssh-login: the flag, its
    "--ssh-login=..." form, or any abbreviation argparse would take for it (--ssh-l, --ssh...)."""
    for argument in arguments:
        flag = argument.split("=", 1)[0]
        if flag.startswith("--") and len(flag) > 2 and "--ssh-login".startswith(flag):
            return True
    return False


# No credential helper and no prompt for any AI's git (docs/security.md, "No keychain for an AI's git"): the person's
# global config on a Mac names credential.helper=osxkeychain, and an AI's git asking it for a credential put a keychain
# dialog on his screen (Glenn, 2026-12-17). Rules in briefs did not stop it; this does, for every driver and all it runs.
# The same as the rpc driver's git_grant.no_keychain_env and the Claude driver's env.ts noKeychainGitEnv.
NO_CREDENTIAL_HELPER = ("credential.helper", "")
NO_PROMPT_ENV = {"GIT_TERMINAL_PROMPT": "0", "GIT_ASKPASS": "/usr/bin/false", "SSH_ASKPASS": "/usr/bin/false"}


def no_keychain(environ):
    """Add an empty credential.helper to `environ` after the git settings it already carries (GIT_CONFIG_COUNT and its
    pairs), resetting every helper a config file names, and git's and ssh's no-prompt variables (NO_PROMPT_ENV). Once:
    when the last credential.helper among the pairs is already the empty one, no pair is added."""
    count = environ.get("GIT_CONFIG_COUNT", "0")
    if not re.fullmatch(r"[0-9]{1,4}", count):
        raise ValueError(f"GIT_CONFIG_COUNT is not a number: {count[:40]}")
    i = int(count)
    environ.update(NO_PROMPT_ENV)
    helpers = [environ.get(f"GIT_CONFIG_VALUE_{n}") for n in range(i)
               if environ.get(f"GIT_CONFIG_KEY_{n}") == NO_CREDENTIAL_HELPER[0]]
    if helpers and helpers[-1] == NO_CREDENTIAL_HELPER[1]:
        return
    environ[f"GIT_CONFIG_KEY_{i}"], environ[f"GIT_CONFIG_VALUE_{i}"] = NO_CREDENTIAL_HELPER
    environ["GIT_CONFIG_COUNT"] = str(i + 1)


def push_guard(environ, home=None):
    """Add core.hooksPath = the push guard's git-hooks to `environ`, after the git settings it already carries
    (GIT_CONFIG_COUNT and its pairs), as with-push-guard did for Claude alone. Returns the hooks directory, or None,
    when no guard is installed: the server says so once, in its own log (src/server/home.h pushGuardNotice), and this
    runs at every AI start. A guard another user owns or could change is refused."""
    place = Path(home or Path.home()) / PUSH_GUARD
    try:
        root = place.resolve(strict=True)
    except FileNotFoundError:
        return None
    hooks = root / "git-hooks"
    for path in (root, hooks):
        info = os.stat(path)
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o022:
            raise ValueError(f"the push guard {path} must be a directory of this user's that no one else can change")
    count = environ.get("GIT_CONFIG_COUNT", "0")
    if not re.fullmatch(r"[0-9]{1,4}", count):
        raise ValueError(f"GIT_CONFIG_COUNT is not a number: {count[:40]}")
    i = int(count)
    environ[f"GIT_CONFIG_KEY_{i}"] = "core.hooksPath"
    environ[f"GIT_CONFIG_VALUE_{i}"] = str(hooks)
    environ["GIT_CONFIG_COUNT"] = str(i + 1)
    return hooks


def private_dirs(path):
    """`path` and each folder above it that is missing, made owner only (0700) whatever the login's umask. Path.mkdir's
    mode applies to the last folder alone: under umask 002 (Ubuntu's default with a group per user) the parents it makes
    are 0775, and the RPC driver refuses an account under a group-writable ~/.nexus or ~/.nexus/server
    (account_runtime.home_for), so every AI on that host would stop."""
    missing = []
    while not path.exists():
        missing.append(path)
        path = path.parent
    for folder in reversed(missing):
        try:
            folder.mkdir(mode=0o700)
        except FileExistsError:
            pass


def publish_ai_info(identity, cwd, model, effort):
    directory = Path.home() / ".nexus/server/ai-info"
    private_dirs(directory)
    data = {"pronouns": identity.get("pronouns", ""), "repository": identity["repository"], "directories": list(dict.fromkeys(
        path for path in [cwd, *identity["writable_dirs"]] if path)), "model": model, "effort": effort}
    with tempfile.NamedTemporaryFile(mode="w", dir=directory, delete=False) as temp:
        try:
            json.dump(data, temp)
            temp.flush()
            os.replace(temp.name, directory / (identity["ai"] + ".json"))
        finally:
            Path(temp.name).unlink(missing_ok=True)


def read_profile_file(directory, name):
    fd = os.open(name, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW, dir_fd=directory)
    with os.fdopen(fd, "rb") as stream:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise ValueError(f"{name} must be a regular file with one link")
        data = stream.read(MAX_SOURCE + 1)
    if len(data) > MAX_SOURCE:
        raise ValueError(f"{name} exceeds {MAX_SOURCE} bytes")
    return data.decode("utf-8")


def settings(answer):
    if not isinstance(answer, dict) or answer.keys() - {"model", "effort"}:
        raise ValueError("driver_start must return a dictionary with only model and effort")
    if "model" in answer and (not isinstance(answer["model"], str) or
                              not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9._:/-]{0,63}", answer["model"])):
        raise ValueError("model must be a model identifier of 1 to 64 characters")
    if "effort" in answer and answer["effort"] not in EFFORTS:
        raise ValueError("effort must be one of " + ", ".join(EFFORTS))
    return answer


# Before nexus called its AIs "AI" (2026-11-25), a profile's policy.star read the AI's name as context["friend"] and
# its config.json kept the AIs' settings under "friends". For one release both still work, and say so in the server's
# log (old_name_notices, on stderr, which the server's log is): the context carries the name under "ai" and "friend",
# and an old "friends" also reads as "ais" ("ais" wins when both are there). Nexus itself writes only "ai" and "ais"
# (policy/example). The words stay here only.
OLD_NAME_NOTICE = "nexus_policy: old name read for one release, rename it: "


def old_name_notices(source, config):
    notices = []
    if re.search(r"""["']friend["']""", source):
        notices.append(OLD_NAME_NOTICE + 'policy.star says "friend" (context["friend"]); it is context["ai"] now')
    if "friends" in config:
        notices.append(OLD_NAME_NOTICE + 'config.json keeps the AIs\' settings under "friends"; it is "ais" now')
    return notices


def old_profile_names(context, config):
    if "ai" in context:
        context = {**context, "friend": context["ai"]}
    if "friends" in config and "ais" not in config:
        config = {**config, "ais": config["friends"]}
    return context, config


def evaluate(profile, context):
    directory = os.open(profile, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        source = read_profile_file(directory, "policy.star")
        config = json.loads(read_profile_file(directory, "config.json"))
    finally:
        os.close(directory)
    if not isinstance(config, dict):
        raise ValueError("config.json must contain a JSON object")
    for notice in old_name_notices(source, config):
        print(notice, file=sys.stderr)
    context, config = old_profile_names(context, config)
    # The host supplies plain, frozen data. No loader or host callbacks. A script
    # cannot print a protocol line. Both module initialization and the hook are metered.
    module = starlark.exec_file(
        source + "\n_nexus_answer = driver_start(_nexus_context, _nexus_config)\n",
        filename="policy.star",
        predeclared={"_nexus_context": starlark.to_value(context), "_nexus_config": starlark.to_value(config)},
        universal={"print": None}, max_steps=50000, max_allocs=2 * 1024 * 1024)
    answer = module.get("_nexus_answer")
    if not isinstance(answer, starlark.Dict) or len(answer) > 2:
        raise ValueError("driver_start must return a dictionary with only model and effort")
    return settings(dict(answer.items()))


# driver_start's limits: 3 s of wall time for the whole evaluation, 2 s of CPU and (on Linux) 256 MiB of address space
# for the process that runs it. Never raised to make a slow machine pass (decision).
EVALUATION_SECONDS = 3
EVALUATION_CPU_SECONDS = 2
EVALUATION_MEMORY = 256 * 1024 * 1024
MAX_EVALUATION_REPLY = 64 * 1024


def evaluate_in_child(profile, context, reply):
    """The forked child's whole life: its limits, then driver_start, its answer or its error on `reply` as one JSON
    object. Returns the exit status; the caller leaves with os._exit, so nothing of the launcher's runs twice."""
    import resource
    notices = io.StringIO()
    try:
        # As the old fresh evaluator had them: no environment, the root as its directory. Its CPU time began at 0 at
        # the fork, so the limit counts the evaluation alone.
        os.environ.clear()
        os.chdir("/")
        resource.setrlimit(resource.RLIMIT_CPU, (EVALUATION_CPU_SECONDS, EVALUATION_CPU_SECONDS))
        if sys.platform.startswith("linux"):
            resource.setrlimit(resource.RLIMIT_AS, (EVALUATION_MEMORY, EVALUATION_MEMORY))
        sys.stderr = notices
        answer = {"answer": evaluate(profile, context)}
        status = 0
    except Exception as exc:
        answer = {"error": " ".join(str(exc).splitlines())[:500]}
        status = 1
    answer["notices"] = [line[:500] for line in notices.getvalue().splitlines()[:4] if line.startswith(OLD_NAME_NOTICE)]
    data = json.dumps(answer).encode()
    while data:
        data = data[os.write(reply, data):]
    return status


def decision(profile, context, seconds=EVALUATION_SECONDS, clock=time.monotonic):
    """driver_start's answer, bounded independently of the real driver's lifetime and its process limits.

    It runs in a child forked from this launcher, which has already started Python and imported Starlark: before
    2026-12-03 each decision started a second interpreter (`python -I -m nexus_policy _evaluate`) that imported it all
    again, 30-150 ms of the limits before driver_start's first step, and on a loaded machine that start alone ran
    past them (the wall limit on an overloaded Studio; SIGKILL from the CPU limit on a CI runner at load 104). The
    child's limits are the same; only the evaluation is inside them now. `clock` is time.monotonic but for a test,
    which passes its own to reach the deadline without waiting."""
    sys.stdout.flush()
    sys.stderr.flush()
    reply, write = os.pipe()
    pid = os.fork()
    if pid == 0:
        status = 1
        try:
            os.close(reply)
            status = evaluate_in_child(profile, context, write)
        finally:
            os._exit(status)
    os.close(write)
    data, finished = b"", False
    try:
        deadline = clock() + seconds
        while True:
            left = deadline - clock()
            if left <= 0:
                raise ValueError(f"driver_start did not finish within {seconds} seconds (the policy evaluator was "
                                 "stopped)")
            ready, _, _ = select.select([reply], [], [], left)
            if not ready:
                continue
            chunk = os.read(reply, 65536)
            if not chunk:
                finished = True
                break
            data += chunk
            if len(data) > MAX_EVALUATION_REPLY:
                raise ValueError("the policy evaluator's answer is too long")
    finally:
        os.close(reply)
        if not finished:
            os.kill(pid, signal.SIGKILL)
        _, status = os.waitpid(pid, 0)
    if os.WIFSIGNALED(status):
        # SIGKILL or SIGXCPU: past its CPU limit (or stopped by the system); the cause is said, never swallowed.
        raise ValueError(f"policy evaluator exited -{os.WTERMSIG(status)}"
                         + (f" (stopped at its {EVALUATION_CPU_SECONDS} s CPU limit, or by the system)"
                            if os.WTERMSIG(status) in (signal.SIGKILL, signal.SIGXCPU) else ""))
    try:
        answer = json.loads(data)
    except ValueError:
        answer = None
    if not isinstance(answer, dict):
        raise ValueError(f"policy evaluator exited {os.waitstatus_to_exitcode(status)} without an answer")
    # The evaluator's only other output is its old-name notices: passed on to the server's log.
    for line in answer.get("notices", [])[:4]:
        print(str(line)[:500], file=sys.stderr)
    if "error" in answer or os.waitstatus_to_exitcode(status):
        raise ValueError(str(answer.get("error") or "")[:500] or
                         f"policy evaluator exited {os.waitstatus_to_exitcode(status)}")
    return settings(answer.get("answer"))


def cli():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    check = commands.add_parser("check", help="show one decision without starting a driver")
    check.add_argument("profile", type=Path)
    check.add_argument("ai")
    check.add_argument("--account", default="")
    check.add_argument("--resuming", action="store_true")
    driver = commands.add_parser("driver", help="apply driver_start, then run the configured Claude driver")
    driver.add_argument("profile", type=Path)
    driver.add_argument("ai")
    driver.add_argument("node")
    driver.add_argument("entry")
    driver.add_argument("arguments", nargs=argparse.REMAINDER)
    bus = commands.add_parser("bus-grants", help="list enabled AI, harness and loopback endpoint grants for nexus-server")
    bus.add_argument("profile", type=Path)
    roster = commands.add_parser("bus-roster", help="list enabled registry AIs and their server-owned inboxes")
    roster.add_argument("profile", type=Path)
    roster.add_argument("--startup-policy", action="store_true")
    inspect = commands.add_parser("identity", help="verify the AI definition and home without starting a model")
    inspect.add_argument("profile", type=Path)
    inspect.add_argument("ai")
    inspect.add_argument("--harness")
    # "friend-driver": this command's name before the friend names became AI, which an older drivers file still
    # names (src/server/driver_table.h kOldAIDriver). The word stays here only.
    launch = commands.add_parser("ai-driver", aliases=["friend-driver"],
                                 help="start a nexus driver with its AI's standing instructions")
    launch.add_argument("profile", type=Path)
    launch.add_argument("ai")
    launch.add_argument("harness")
    launch.add_argument("program")
    launch.add_argument("arguments", nargs=argparse.REMAINDER)
    primary = commands.add_parser("primary-driver", help="start the initial harness conversation")
    primary.add_argument("harness", choices=("claude", "codex", "antigravity", "grok", "muse"))
    primary.add_argument("program")
    primary.add_argument("arguments", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if args.command == "friend-driver":
        print(OLD_NAME_NOTICE + "the drivers file says `nexus_policy friend-driver`; it is `ai-driver` now", file=sys.stderr)
        args.command = "ai-driver"
    if args.command in ("driver", "ai-driver", "primary-driver"):
        try:
            raise_open_file_limit()
        except (OSError, ValueError, subprocess.SubprocessError) as exc:
            print(f"nexus driver policy: could not raise the open-file limit: {exc}", file=sys.stderr)
        os.environ.pop("SSH_AUTH_SOCK", None)
        os.environ.pop("SSH_AGENT_PID", None)
    # A server's health check (docs/driver-protocol.md, "Checking that a driver can start"): the launcher does what a
    # start does and writes nothing, and its error says which step failed.
    checking = "--check" in getattr(args, "arguments", [])
    step = "arguments" if args.command == "primary-driver" else "definition"
    try:
        # Deploy logins (ssh_login_flags; nexus_ssh action login): only this launcher gives --ssh-login, and only to an
        # ai-driver, from the profile's list and for the AI the server named (args.ai). One on any driver's own command
        # line, in any spelling the rpc driver's parser would take, is refused: driver, ai-driver and primary-driver.
        if args.command in ("driver", "ai-driver", "primary-driver") and names_ssh_login(args.arguments):
            raise ValueError("--ssh-login is the launcher's own: the drivers file never names it, in any spelling")
        if args.command == "primary-driver":
            if not os.path.isabs(args.program):
                raise ValueError("the primary driver program must have an absolute path")
            if (args.harness in ("claude", "codex") and "--limit" not in args.arguments
                    and "--no-sandbox" not in args.arguments):
                args.arguments.extend(["--limit", "cwd"])
            no_keychain(os.environ)
            push_guard(os.environ)
            exec_with_context(args.program, args.arguments, "--primary-context-fd", PRIMARY_CONTEXT)
        if args.command in ("identity", "ai-driver", "bus-grants", "bus-roster"):
            directory = os.open(args.profile, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
            try:
                config = json.loads(read_profile_file(directory, "identities.json"))
                os.environ.pop("NEXUS_WORK_ROUTES", None)
                if args.command == "ai-driver" and args.harness in ("claude", "antigravity"):
                    try:
                        routes = json.loads(read_profile_file(directory, "work-routes.json"))
                    except FileNotFoundError:
                        routes = {}
                    if args.ai in routes:
                        os.environ["NEXUS_WORK_ROUTES"] = json.dumps(routes[args.ai])
                # The closed list of git hosts beyond github.com (git_hosts.py): the profile's config.json, when it
                # names any. Read here, outside every wall; a profile with no config.json names none.
                git_config = {}
                if args.command == "ai-driver":
                    try:
                        git_config = json.loads(read_profile_file(directory, "config.json"))
                    except FileNotFoundError:
                        git_config = {}
            finally:
                os.close(directory)
            if args.command in ("bus-grants", "bus-roster"):
                if args.command == "bus-roster":
                    rows = bus_roster(config, args.startup_policy)
                    print("nexus-bus-roster-v1")
                else:
                    rows = bus_grants(config)
                for row in rows:
                    print("\t".join(row))
                return 0
            # The one list of directories an AI writes (ai_identity.write_grants): the server's (WRITERS_VARIABLE) with
            # the registry's homes and writable_dirs, computed once here. Every configured directory is checked against
            # it, and the driver is handed it, so each layer refuses a directory inside the same ones.
            writers = None
            if args.command == "ai-driver" and "--no-sandbox" not in args.arguments:
                writers = write_grants(config)
                for pos in range(len(args.arguments) - 1):
                    if args.arguments[pos] in ("--read-dir", "--write-dir"):
                        refused = directory_refusal(args.arguments[pos + 1], writers)
                        if refused:
                            raise ValueError(f"{args.ai}: {args.arguments[pos]} {args.arguments[pos + 1]} {refused}")
                os.environ[WRITERS_VARIABLE] = ":".join(sorted(w for w in writers if ":" not in w))
            instructions, identity = resolve(config, args.ai, args.harness, writers=writers)
            if args.command == "identity":
                print(json.dumps(identity))
                return 0
            # Driver programs may have leading arguments (e.g. a Node entry point).
            def option(key):
                for pos in range(len(args.arguments) - 2, -1, -1):
                    if args.arguments[pos] == key:
                        return args.arguments[pos + 1]
                return ""
            context = {"ai": args.ai, "provider": args.harness, "account": option("--account"),
                       "resuming": bool(option("--resume")), "identity": identity}
            defaults = decision(args.profile.absolute(), context)
            if identity["model"] and identity["model"] != identity["harness"]:
                defaults.setdefault("model", identity["model"])
            extra = [item for key, value in defaults.items() if not option("--" + key)
                     for item in ("--" + key, value)]
            # No sandbox only when the server says so: ais.json's "admin" (docs/accounts.md "admin"), passed as
            # --no-sandbox. The registry's old startup.no_sandbox grants nothing any more.
            admin = "--no-sandbox" in args.arguments
            if admin and option("--limit"):
                raise ValueError("--no-sandbox conflicts with the instance directory limit")
            if not admin and args.harness == "claude" and not option("--limit"):
                extra.extend(["--limit", "cwd"])
            for path in ([] if admin else identity["writable_dirs"]):
                extra.extend(["--write-dir", path])
            # Existing registry rows keep their driver listener until the inbox owner transfers it.
            if identity["bus_listener"] and not identity["bus_owner"]:
                if args.harness != "claude":
                    raise ValueError("a driver-owned bus_listener requires a Claude AI")
                extra.extend(["--bus-listener", args.ai + "@" + identity["bus_listener"]])
            project_bus = (args.harness == "antigravity" and option("--limit") == "cwd"
                           and option("--project-root") and option("--project-root") == option("--cwd"))
            if identity["bus_owner"] == "nexus-server" and (args.harness in ("claude", "codex") or project_bus):
                extra.extend(["--bus-sender", args.ai + "@" + identity["bus_listener"]])
            # Every harness takes readable_dirs, as it takes writable_dirs: Claude's wall, Codex's sandbox profile, and
            # the project shell's wall for every other harness (drivers/rpc project_tools.extra_dirs).
            for path in ([] if admin else identity["readable_dirs"]):
                extra.extend(["--read-dir", path])
            # Every sandboxed AI whose home is a GitHub repository gets that repository through its driver
            # (git_grant): the driver runs ssh to it outside the sandbox, so no key or token is in the AI's reach.
            # github_ssh_alias is the AI's own login when it has one (an ssh alias whose key is its own); without
            # one, the person's own GitHub login as ssh has it for github.com (Glenn, 2026-11-29: "Until I create it,
            # the github they can use is my own"; docs/security.md, "GitHub for an AI").
            repo = re.fullmatch(r"https://github[.]com/([A-Za-z0-9_-]+/[A-Za-z0-9_.-]+)", identity.get("repository") or "")
            walled = not admin and (args.harness != "claude" or option("--limit") == "cwd" or "--limit" in extra)
            if walled and repo:
                alias = identity["github_ssh_alias"] or "github.com"
                if not re.fullmatch(r"[a-z0-9][a-z0-9.-]*", alias) or ".." in alias:
                    raise ValueError("invalid GitHub SSH grant")
                if args.harness == "claude":
                    extra.extend(["--git-remote", f"git@{alias}:{repo[1].removesuffix('.git')}.git"])
                elif identity["github_ssh_alias"]:
                    extra.extend(["--git-alias", alias])
            if walled:
                # A home on a second git host (docs/policy.md "Git hosts"): the host is read here from the AI's own
                # registry row and must be on the closed list; the driver is given the list's address, user, port and
                # pinned key name and the AI's own ssh alias for that host. With no alias of its own the AI gets no
                # grant, and the server's log says why: nothing falls back to the person's login or another AI's alias.
                # A remote on github.com is never taken here: its grant is the one above. Then the extra routes,
                # wherever the home is: one more --git-host per listed host where the AI has its own alias and a list
                # of repositories, each reaching exactly the repositories listed; the home's route is unchanged by
                # them (git_host_flags).
                values, said = git_host_flags(git_config, args.ai, identity.get("repository") or "")
                for line in said:
                    print(f"nexus_policy: {line}", file=sys.stderr)
                for value in values:
                    extra.extend(["--git-host", value])
            # Deploy logins for the AI the server named (args.ai), from the profile's list (ssh_login_flags); one on the
            # drivers file's line was refused above.
            if walled:
                values, said = ssh_login_flags(git_config, args.ai, server_login(), server_home())
                for line in said:
                    print(f"nexus_policy: {line}", file=sys.stderr)
                for value in values:
                    extra.extend(["--ssh-login", value])
            # Every AI's git gets no credential helper and no prompt (no_keychain), and the push guard, whatever its
            # harness (push_guard).
            no_keychain(os.environ)
            push_guard(os.environ)
            # And its own identity, author and committer, over the login's (ai_identity.git_identity): each driver
            # gives the four variables to the AI's commands (tests/driver/git_identity_cases.json).
            os.environ.update(git_identity_env(identity["git_name"], identity["git_email"]))
            if not checking:
                publish_ai_info(identity, option("--cwd"), defaults.get("model", ""), defaults.get("effort", ""))
            # The project's AGENTS.md for every harness, once per session: it rides the startup context, which each
            # driver gives its harness once (docs/policy.md, "The project's AGENTS.md").
            room = (MAX_STARTUP_CONTEXT - STARTUP_MARGIN - len(instructions.encode())
                    - len(nova_steer.instructions().encode()))
            instructions = instructions.rstrip("\n") + project_agents(option("--project-root") or option("--cwd"), room)
            step = "arguments"
            exec_with_context(args.program, [*args.arguments, *extra], "--startup-context-fd", instructions)
        if args.command == "check":
            context = {"ai": args.ai, "provider": "claude", "account": args.account, "resuming": args.resuming}
            print(json.dumps(decision(args.profile.absolute(), context), sort_keys=True))
            return 0
        # The driver takes pairs. Let its own parser validate them, unchanged.
        flags = dict(zip(args.arguments[::2], args.arguments[1::2]))
        context = {"ai": args.ai, "provider": "claude", "account": flags.get("--account", ""),
                   "resuming": "--resume" in flags}
        answer = decision(args.profile.absolute(), context)
        defaults = [item for key, value in answer.items() if "--" + key not in flags
                    for item in ("--" + key, value)]
        no_keychain(os.environ)
        os.execv(args.node, [args.node, args.entry, *defaults, *args.arguments])
    except (OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as error:
        cause = "nexus driver policy: " + " ".join(str(error).splitlines())[:500]
        if args.command in ("driver", "ai-driver", "primary-driver"):
            harness = getattr(args, "harness", "claude")
            # A stand-in hello, so that the error after it is read: this launcher runs nothing, so it keeps to any
            # limit, and says so. A hello without "limit" had the server refuse a limited AI for the limit and
            # never read the real cause below (src/server/supervisor.cpp limitRefusal_).
            features = ["limit", "check"] if checking else ["limit"]
            print(json.dumps({"kind": "hello", "protocol": 1, "harness": harness, "features": features}))
            fix = ("Check the primary driver command in the server configuration and retry." if args.command == "primary-driver"
                   else "Check the server profile with nexus_policy check and retry.")
            fields = {}
            if checking:
                fields["check"] = step
                if isinstance(error, HomeUnreadable):
                    fields.update(check="home", path=error.path)
                    if sys.platform == "darwin" and error.errno == errno.EPERM:
                        fix = "Allow nexus-server to read this folder in macOS privacy settings."
                    else:
                        fix = "Let the server's user list the AI's home, or correct its home in the AI registry."
                elif isinstance(error, OSError) and error.filename and os.path.isabs(error.filename):
                    fields["path"] = os.fsdecode(error.filename)
                if getattr(error, "errno", None) in errno.errorcode:
                    fields["errno"] = errno.errorcode[error.errno]
            print(json.dumps({"kind": "error", "code": "other", "cause": cause, "fix": fix, **fields}))
        else:
            print(cause, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(cli())
