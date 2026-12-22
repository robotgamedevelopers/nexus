"""GitHub for an AI through its driver: the AI's own `git pull` and `git push` reach GitHub with no key in its sandbox.

The driver listens on two unix sockets, one per Git service. The AI's git reaches them through Git's ext transport
(`url.<ext>.insteadOf` for GitHub's ssh and https URLs) and the `git-connect` helper beside this file, which sends the
repository's name and then the Git protocol stream. For each connection the driver runs ssh itself, outside the
sandbox, to github.com with the person's ssh setup for `alias` ("github.com": the person's own GitHub login, Glenn
2026-11-29), and writes one line to the server log. The AI reads neither the key nor the token, and its connections
reach only github.com and only Git's two services.

An AI's grant directory is the same every turn and across driver restarts (`/var/tmp/nexus-git-<uid>-<ai>`, GitGrant._stable),
and the sockets are bound each turn. Every URL names the login's own copy of the helper (`/var/tmp/nexus-git-<uid>`,
GitGrant._helper), which no turn removes, and the helper takes the turn's sockets from NEXUS_GIT_GRANT: a URL the AI kept
(in a remote, a script) works in every later turn, also one from a turn that served from a fresh directory (Johnny,
2026-12-02: "The first fetch died with 'No such file or directory' on git-connect").

A second git host (docs/policy.md, "Git hosts"). The launcher may give the driver routes (--git-host, GitRoute, once
each): a host of the server's closed list, with its address, user, port and the name its key is pinned under, and the
AI's own ssh alias for it; the home's route reaches its one `repository`, an extra route the `repositories` it lists
("owner/name", or "owner/*": every repository of that owner and no other). The grant then also takes over those
hosts' ssh URLs. The AI's git names the host with the repository ("@<host>/<owner>/<repo>", written by the insteadOf
rewrite, never by the helper); the driver matches it against the routes it was given and refuses any other host and
any repository no route there lists, so what the walled side says can only pick among what the server already chose.
Without a route nothing here changes: github.com alone, argv for argv and setting for setting."""
import asyncio
import fcntl
import json
import os
import re
import shutil
import stat
import sys
import tempfile
from pathlib import Path

ALIAS = re.compile(r"[a-z0-9][a-z0-9.-]*")
REPOSITORY = re.compile(r"[A-Za-z0-9][A-Za-z0-9_-]*/[A-Za-z0-9_.-]+")
SERVICES = ("git-upload-pack", "git-receive-pack")
# An AI name a stable grant directory may carry (GitGrant._stable): the names ais.json gives.
STABLE_NAME = re.compile(r"[a-z0-9][a-z0-9_-]{0,63}")
HELPER = Path(__file__).with_name("git-connect")
# How long a grant's close waits for its open connections (GitGrant.__aexit__). Server.wait_closed waits for every open
# handler from Python 3.12, and a handler lasts as long as its ssh to github.com, which a stalled network holds with no
# end; the close runs in every turn's wrap-up, also when the driver's input ends (docs/driver-protocol.md rule 9), so it
# is bounded: under the server's 2 s from closing a driver's input to its SIGTERM (policy/rules/config.json end_grace_ms).
CLOSE_LIMIT = 1.0
# Every way git spells a GitHub repository's URL (git help fetch, GIT URLS), each taken over by the grant: one left out
# sends git to ssh inside the wall, which holds no key and cannot read ~/.ssh/known_hosts (Johnny, 2026-12-01).
GITHUB_URLS = ("git@github.com:", "ssh://git@github.com/", "https://github.com/", "github.com:", "ssh://github.com/",
               "git://github.com/", "http://github.com/", "git+ssh://git@github.com/", "ssh+git://git@github.com/")


def log(ai, tool, target, command, result):
    """One plain line per brokered call; the driver's stderr is the server log."""
    print(f"nexus broker: ai={ai or '-'} tool={tool} target={target} command={command} result={result}",
          file=sys.stderr, flush=True)


def parse_alias(alias):
    if not ALIAS.fullmatch(alias or "") or ".." in alias:
        raise ValueError("Invalid GitHub ssh alias.")
    return alias


def parse_repository(name):
    """"owner/repo" from what the AI's git asked for (owner/repo or owner/repo.git), or ValueError."""
    name = name.removesuffix("/").removesuffix(".git")
    if not REPOSITORY.fullmatch(name) or ".." in name:
        raise ValueError("Invalid GitHub repository.")
    return name


GIT_HOST = re.compile(r"[a-z0-9][a-z0-9.-]{0,252}")
GIT_USER = re.compile(r"[a-z_][a-z0-9_-]{0,31}")
ROUTE_FIELDS = ("alias", "host", "host_key", "port", "repository", "user")
# An extra route (the launcher's git_extra_routes): the same, with the list of repositories in place of the home's one.
EXTRA_ROUTE_FIELDS = ("alias", "host", "host_key", "port", "repositories", "user")
REPOS_MAX = 256
OWNER = re.compile(r"[A-Za-z0-9][A-Za-z0-9_-]*")
NAME = re.compile(r"[A-Za-z0-9._-]+")


def is_repo_pattern(text):
    """One entry of an extra route's list, as the launcher reads it (policy/nexus_policy.py is_git_repo_pattern):
    "owner/name" or "owner/*"; no "..", no "%", one "/", no ".git" at the end."""
    if not isinstance(text, str) or len(text) > 512:
        return False
    owner, slash, name = text.partition("/")
    if slash != "/" or not OWNER.fullmatch(owner):
        return False
    return name == "*" or (bool(NAME.fullmatch(name)) and name != "." and ".." not in name and not name.endswith(".git"))


def repo_matches(pattern, repository):
    """Whether a list's entry takes `repository` (owner/name, from parse_repository): the same text, or for "owner/*"
    the same owner; compared exactly, case and all (nexus_policy git_repo_matches)."""
    owner, _, name = pattern.partition("/")
    if name == "*":
        return repository.count("/") == 1 and repository.partition("/")[0] == owner
    return repository == pattern


class GitRoute:
    """A second git host for this AI, as the launcher read it from the server's closed list (policy/nexus_policy.py
    git_route and git_extra_routes): `host` (what ssh connects to), `user`, `port`, `host_key` (the name its key is
    pinned under in known_hosts), `alias` (the AI's own ssh alias for the host: its key and no other), and either
    `repository` (its home there; `repositories` None) or `repositories` (an extra route's list of "owner/name" and
    "owner/*"; `repository` None). Never github.com, whose grant is the driver's own."""

    def __init__(self, host, user, port, host_key, alias, repository=None, repositories=None):
        for name in (host, host_key, alias):
            if not isinstance(name, str) or not GIT_HOST.fullmatch(name) or ".." in name:
                raise ValueError("Invalid git host route.")
        if (host == "github.com" or not isinstance(user, str) or not GIT_USER.fullmatch(user)
                or type(port) is not int or not 1 <= port <= 65535 or (repository is None) == (repositories is None)):
            raise ValueError("Invalid git host route.")
        self.host, self.user, self.port, self.host_key, self.alias = host, user, port, host_key, alias
        self.repository = self.repositories = None
        if repository is not None:
            if not isinstance(repository, str):
                raise ValueError("Invalid git host route.")
            self.repository = parse_repository(repository)
        else:
            if (not isinstance(repositories, list) or not 1 <= len(repositories) <= REPOS_MAX
                    or not all(is_repo_pattern(each) for each in repositories)
                    or len(set(repositories)) != len(repositories)):
                raise ValueError("Invalid git host route.")
            self.repositories = tuple(repositories)

    def takes(self, repository):
        """Whether this route reaches `repository` (owner/name): the home's one, or one its list takes."""
        if self.repository is not None:
            return repository == self.repository
        return any(repo_matches(pattern, repository) for pattern in self.repositories)

    def connection(self):
        return (self.host, self.user, self.port, self.host_key, self.alias)

    def urls(self):
        """Every way git spells an ssh URL on this host, each taken over by the grant: one left out sends git to ssh
        inside the wall, which holds no key (GITHUB_URLS)."""
        at, host, port = self.user + "@" + self.host, self.host, str(self.port)
        return (f"{at}:", f"ssh://{at}/", f"{host}:", f"ssh://{host}/", f"ssh://{at}:{port}/", f"ssh://{host}:{port}/",
                f"git+ssh://{at}/", f"ssh+git://{at}/")


def parse_route(text):
    """The launcher's --git-host value, a JSON object of exactly ROUTE_FIELDS (the home's route) or EXTRA_ROUTE_FIELDS
    (an extra route), as a GitRoute; or ValueError."""
    try:
        fields = json.loads(text)
    except (TypeError, ValueError):
        raise ValueError("Invalid git host route.") from None
    if not isinstance(fields, dict) or sorted(fields) not in (list(ROUTE_FIELDS), list(EXTRA_ROUTE_FIELDS)):
        raise ValueError("Invalid git host route.")
    return GitRoute(**fields)


def parse_routes(texts):
    """Every --git-host the launcher gave, as a tuple of GitRoutes; or ValueError. At most one is the home's, and the
    routes to one host agree on how it is reached (its address, user, port, pinned key name and the AI's alias), as
    the launcher reads them from one entry of the list: two that differ are refused whole, never one chosen."""
    routes = tuple(parse_route(text) for text in (texts or ()))
    if sum(route.repository is not None for route in routes) > 1:
        raise ValueError("Invalid git host route.")
    by_host = {}
    for route in routes:
        if by_host.setdefault(route.host, route.connection()) != route.connection():
            raise ValueError("Invalid git host route.")
    return routes


def _routes(route):
    """A GitRoute, a sequence of them, or None, as a tuple."""
    if route is None:
        return ()
    return (route,) if isinstance(route, GitRoute) else tuple(route)


def split_request(line, route=None):
    """What the AI's git asked for, as (route or None, "owner/repo"): a bare repository is github.com's; "@<host>/..."
    names a second git host, which must be the host of a route this driver was given (`route`: a GitRoute, a sequence
    of them, or None), and on it a repository one of those routes takes: the home's one, or one an extra route lists.
    The alias's key may read others there, and the grant reaches none of them (Johnny, 2026-12-10, on #1338), as the
    Claude driver's grant does (drivers/claude/src/git-grant.ts gitRouteRequest). Anything else is a ValueError: the
    walled side picks among what the server chose, and never adds to it."""
    if not line.startswith("@"):
        return None, parse_repository(line)
    routes = _routes(route)
    host, slash, repository = line[1:].partition("/")
    there = [each for each in routes if each.host == host]
    if slash != "/" or not there:
        raise ValueError("Unknown git host.")
    repository = parse_repository(repository)
    if repository.endswith(".git"):
        # One .git is taken off what is asked, and no listed name ends in .git: a second would make the name decided
        # and the name ssh asks for (ssh_argv takes one off again) two different repositories.
        raise ValueError("Invalid GitHub repository.")
    for each in there:
        if each.takes(repository):
            return each, repository
    if all(each.repository is not None for each in there):
        raise ValueError("Not this AI's home on that git host.")
    raise ValueError("Not a repository this AI's routes reach on that git host.")


def git_error(why):
    """One Git error packet, "ERR nexus: <why>": the first thing git reads from a host, and on it git says "remote
    error" and ends. git-connect (printf|cat|nc -U) passes nothing back when the driver only closes the socket, and git
    waits for the host's first line for ever; with this packet it ends at once, and the helper with it (Johnny,
    2026-12-10, on #1338). `why` is the driver's own words, never what the walled side sent."""
    body = ("ERR nexus: " + why + "\n").encode()
    return b"%04x" % (len(body) + 4) + body


def ssh_argv(alias, repository, service, route=None):
    """The ssh the driver runs for one connection: only github.com, or with `route` only that host, on the port, as the
    user and against the pinned key name the server's list gives; only one of Git's two services."""
    if service not in SERVICES:
        raise ValueError("Unknown Git service.")
    if route is not None:
        return ["/usr/bin/ssh", "-T", "-oBatchMode=yes", "-oStrictHostKeyChecking=yes", "-oClearAllForwardings=yes",
                "-oForwardAgent=no", "-oHostname=" + route.host, "-oHostKeyAlias=" + route.host_key,
                "-p", str(route.port), route.user + "@" + route.alias,
                f"{service} '{parse_repository(repository)}.git'"]
    return ["/usr/bin/ssh", "-T", "-oBatchMode=yes", "-oStrictHostKeyChecking=yes", "-oClearAllForwardings=yes",
            "-oForwardAgent=no", "-oHostname=github.com", "-p", "22", "git@" + alias,
            f"{service} '{parse_repository(repository)}.git'"]


def git_env(directory, helper=None, route=None):
    """The environment the AI's commands get: every GitHub URL taken over by the grant's sockets in `directory`,
    through the copy of git-connect in `helper` (the login's own, GitGrant._helper; else the grant directory's). The
    helper reaches the sockets NEXUS_GIT_GRANT names, so a URL kept from an earlier turn reaches this turn's. With
    `route` (a GitRoute or a sequence of them), their hosts' ssh URLs too, each rewritten to name the host before the
    repository (split_request)."""
    helper = helper or directory
    base = f"ext::/bin/sh {helper}/git-connect {directory} %S "
    pairs = [("protocol.ext.allow", "user")] + [(f"url.{base}.insteadOf", url) for url in GITHUB_URLS]
    for each in _routes(route):
        for pair in ((f"url.{base}@{each.host}/.insteadOf", url) for url in each.urls()):
            if pair not in pairs:   # two routes to one host (the home's and an extra) rewrite its URLs once
                pairs.append(pair)
    env = {"GIT_CONFIG_COUNT": str(len(pairs)), "NEXUS_GIT_GRANT": str(directory)}
    for i, (key, value) in enumerate(pairs):
        env[f"GIT_CONFIG_KEY_{i}"] = key
        env[f"GIT_CONFIG_VALUE_{i}"] = value
    return env


# Where the drivers keep their sockets (this grant's, and the project tools' MCP socket): never /tmp or TMPDIR, which every
# sandbox may write (docs/policy.md "The process wall"), so no AI's sandbox can remove another session's socket or reach
# it through a grant. Each sandbox is given its own sockets by name.
DEFAULT_SOCKET_ROOT = "/var/tmp"
# The longest socket root: /var/tmp and a little more. A socket's address holds 104 bytes (macOS) or 108 (Linux), and
# the grant's sockets sit some 60 bytes below the root.
SOCKET_ROOT_MAX = 20


def _sandbox_writable(environ):
    """The directories every AI's sandbox may write (docs/policy.md "The process wall"): TMPDIR and the shared temp
    directories. A socket root inside one of them lets a sandbox remove or replace a session's socket."""
    shared = ["/tmp", "/private/tmp", "/var/folders", "/private/var/folders"]
    if environ.get("TMPDIR"):
        shared.append(environ["TMPDIR"])
    return sorted({os.path.realpath(p) for p in shared})


def socket_root(given, environ=None, shared=None):
    """The drivers' socket root: /var/tmp, or NEXUS_SOCKET_ROOT (`given`) when the server gives one. A CI runner's jobs
    write only their own directory (Glenn, 2026-12-03: "jobs write only their own work dir"), so the fleet's runners
    close /var/tmp to them; the job names a short directory of its own instead, outside its TMPDIR (.github/workflows/
    ci.yml, server-policy-rpc). A root given is an existing directory, absolute and at most SOCKET_ROOT_MAX bytes, or
    the driver refuses to start and says why: never a quiet fall back to /var/tmp. It is also owned by the user the driver
    runs as, writable by that user alone (no group or world write), and not inside what every AI's sandbox writes
    (TMPDIR, /tmp, /var/folders): a root a sandbox can write holds sockets it can remove or replace."""
    environ = os.environ if environ is None else environ
    if not given:
        return DEFAULT_SOCKET_ROOT
    root = given.rstrip("/")
    if not given.startswith("/") or not root:
        raise ValueError(f"NEXUS_SOCKET_ROOT must be an absolute directory other than /, not {given!r}")
    if len(root) > SOCKET_ROOT_MAX:
        raise ValueError(f"NEXUS_SOCKET_ROOT {given!r} is longer than {SOCKET_ROOT_MAX} bytes: a socket's address "
                         "below it would not fit")
    if not os.path.isdir(root):
        raise ValueError(f"NEXUS_SOCKET_ROOT {given!r} is not a directory")
    info = os.stat(root)
    if info.st_uid != os.getuid():
        raise ValueError(f"NEXUS_SOCKET_ROOT {given!r} is not owned by this user (uid {os.getuid()}): another user "
                         "could replace a socket in it")
    if info.st_mode & 0o022:
        raise ValueError(f"NEXUS_SOCKET_ROOT {given!r} is writable by its group or by everyone: any of them could "
                         "replace a socket in it")
    real = os.path.realpath(root)
    for each in _sandbox_writable(environ) if shared is None else sorted({os.path.realpath(p) for p in shared}):
        if real == each or real.startswith(each.rstrip("/") + "/"):
            raise ValueError(f"NEXUS_SOCKET_ROOT {given!r} is inside {each}, which every AI's sandbox can write: it "
                             "could remove or replace a socket in it")
    return root


SOCKET_ROOT = socket_root(os.environ.get("NEXUS_SOCKET_ROOT"))
CODEX_SOCKET_ROOT_MAX = 52


def _ensure_private_dir(path):
    """Ensure `path` is a real non-symlink directory owned by this user with mode 0700."""
    try:
        os.mkdir(path, 0o700)
    except FileExistsError:
        pass
    try:
        fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    except OSError as error:
        raise ValueError(f"Codex socket directory {str(path)!r} is not a real directory: {error}") from error
    try:
        info = os.fstat(fd)
        if info.st_uid != os.getuid():
            raise ValueError(f"Codex socket directory {str(path)!r} is not owned by this user (uid {os.getuid()})")
        if (info.st_mode & 0o777) != 0o700:
            os.fchmod(fd, 0o700)
    finally:
        os.close(fd)


def codex_socket_root(environ=None, home=None):
    """Socket root for Codex's GitGrant: a configured NEXUS_SOCKET_ROOT outside /tmp and /var/tmp, or ~/.nexus/git.

    Codex's macOS Seatbelt profile denies /tmp/** and /private/var/tmp/** with glob rules that override specific grants,
    so Codex's GitGrant cannot live under /var/tmp. ~/.nexus carries only a plain "none", so specific "read" entries on
    ~/.nexus/git/nexus-git-* win while staying within unix socket sun_path limits (< 104 bytes)."""
    env = os.environ if environ is None else environ
    given = env.get("NEXUS_SOCKET_ROOT")
    if given:
        candidate = socket_root(given, environ=env)
        real = Path(candidate).resolve()
        tmp_roots = {Path(p).resolve() for p in ("/tmp", "/private/tmp", "/var/tmp", "/private/var/tmp")}
        if not any(real == root or real.is_relative_to(root) for root in tmp_roots):
            return candidate
    base_home = (Path(home) if home is not None else Path.home()).resolve()
    nexus_dir = base_home / ".nexus"
    git_dir = nexus_dir / "git"
    if len(str(git_dir)) > CODEX_SOCKET_ROOT_MAX:
        return SOCKET_ROOT
    _ensure_private_dir(nexus_dir)
    _ensure_private_dir(git_dir)
    return str(git_dir)


def _install_helper(directory):
    """A fresh copy of git-connect in `directory`, put in place by one rename, so a git running the old copy at that
    moment never finds the name missing. What a sandbox left there is never followed: a link named git-connect is
    replaced by the rename, never written through, and a directory by that name is removed first."""
    fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    try:
        try:
            if stat.S_ISDIR(os.lstat("git-connect", dir_fd=fd).st_mode):
                shutil.rmtree(Path(directory) / "git-connect")
        except FileNotFoundError:
            pass
        stage = f".git-connect-{os.getpid()}"
        out = os.open(stage, os.O_WRONLY | os.O_CREAT | os.O_TRUNC | os.O_NOFOLLOW, 0o700, dir_fd=fd)
        with os.fdopen(out, "wb") as copy:
            copy.write(HELPER.read_bytes())
        os.replace(stage, "git-connect", src_dir_fd=fd, dst_dir_fd=fd)
    finally:
        os.close(fd)


def push_guard(environ):
    """The push guard's git-hooks directory the launcher gave this driver (nexus_policy push_guard: core.hooksPath
    among its GIT_CONFIG pairs), the last one named, or None."""
    try:
        count = int(environ.get("GIT_CONFIG_COUNT", "0"))
    except ValueError:
        return None
    hooks = None
    for i in range(count):
        if environ.get(f"GIT_CONFIG_KEY_{i}") == "core.hooksPath" and os.path.isabs(environ.get(f"GIT_CONFIG_VALUE_{i}", "")):
            hooks = environ[f"GIT_CONFIG_VALUE_{i}"]
    return hooks


def git_config_env(environ):
    """The git settings the launcher gave this driver (GIT_CONFIG_COUNT and its pairs, the push guard's among them), as
    an environment of their own; empty when it gave none or a count that is no number."""
    try:
        count = int(environ.get("GIT_CONFIG_COUNT", "0"))
    except ValueError:
        return {}
    out = {}
    for i in range(count):
        for name in (f"GIT_CONFIG_KEY_{i}", f"GIT_CONFIG_VALUE_{i}"):
            if name not in environ:
                return {}
            out[name] = environ[name]
    return {"GIT_CONFIG_COUNT": str(count), **out} if count else {}


# The AI's own git identity, author and committer, which the launcher gives every driver (policy/ai_identity.py
# git_identity; docs/accounts.md, "An AI's git identity"). git takes them over every config file and every -c.
GIT_IDENTITY_VARIABLES = ("GIT_AUTHOR_NAME", "GIT_AUTHOR_EMAIL", "GIT_COMMITTER_NAME", "GIT_COMMITTER_EMAIL")


def git_identity_env(environ):
    """The AI's git identity the launcher gave this driver, as an environment of its own: all four variables, or none
    when any is missing or empty (a driver started by hand), so an AI never commits half as itself."""
    out = {name: environ.get(name, "") for name in GIT_IDENTITY_VARIABLES}
    return out if all(out.values()) else {}


# No credential helper and no prompt for an AI's git, whatever the person's config names (docs/security.md, "No
# keychain for an AI's git"). The person's global config on a Mac names credential.helper=osxkeychain, so any credential
# lookup by an AI's git (a push or a private fetch over https) put a keychain dialog on his screen (Glenn, 2026-12-17:
# 3-5 prompts in 10 minutes). An empty credential.helper resets the list of helpers every earlier config file built
# (system, global, local, URL-specific ones too); GIT_CONFIG_COUNT pairs are read after them all, and before any -c, so
# a deliberate `git -c credential.helper=...` (nova-secrets exec's clone recipe) still works. With no helper and no
# prompt, git that needs a credential fails at once with "terminal prompts disabled".
NO_CREDENTIAL_HELPER = ("credential.helper", "")
NO_PROMPT_ENV = {"GIT_TERMINAL_PROMPT": "0", "GIT_ASKPASS": "/usr/bin/false", "SSH_ASKPASS": "/usr/bin/false"}


def _config_count(env):
    count = env.get("GIT_CONFIG_COUNT", "0")
    if not re.fullmatch(r"[0-9]{1,4}", count):
        raise ValueError("Invalid GIT_CONFIG_COUNT.")
    return int(count)


def no_keychain_env(env):
    """`env` with no credential helper and no prompt for git (NO_CREDENTIAL_HELPER, NO_PROMPT_ENV): the empty helper
    added after the git settings `env` already gives (GIT_CONFIG_COUNT and its pairs, never clobbered), unless the last
    credential.helper among them is already the empty one (the launcher's, nexus_policy no_keychain), so it is added
    once however many layers apply it."""
    i = _config_count(env)
    out = {**env, **NO_PROMPT_ENV}
    helpers = [env.get(f"GIT_CONFIG_VALUE_{n}") for n in range(i) if env.get(f"GIT_CONFIG_KEY_{n}") == NO_CREDENTIAL_HELPER[0]]
    if helpers and helpers[-1] == NO_CREDENTIAL_HELPER[1]:
        return out
    out.update({f"GIT_CONFIG_KEY_{i}": NO_CREDENTIAL_HELPER[0], f"GIT_CONFIG_VALUE_{i}": NO_CREDENTIAL_HELPER[1],
                "GIT_CONFIG_COUNT": str(i + 1)})
    return out


def with_push_guard(env, hooks):
    """`env` with core.hooksPath = `hooks` added after the git settings it already gives, so an AI's own git runs the
    push guard (docs/security.md, "The push guard")."""
    if not hooks:
        return dict(env)
    i = int(env.get("GIT_CONFIG_COUNT", "0"))
    return {**env, f"GIT_CONFIG_KEY_{i}": "core.hooksPath", f"GIT_CONFIG_VALUE_{i}": hooks,
            "GIT_CONFIG_COUNT": str(i + 1)}


class GitGrant:
    """Serves the two sockets while open (`async with`); `directory`, `sockets` and `env` are what the sandbox gets."""

    def __init__(self, alias="github.com", *, ai="", spawn=None, base=SOCKET_ROOT, route=None):
        self.alias = parse_alias(alias)
        self.route = _routes(route)     # the routes to second git hosts (GitRoute each), or none: github.com alone
        self.ai = ai
        self._spawn = spawn or self._ssh
        self._base = base
        self._servers = []
        self._procs = set()     # the ssh of each connection being served (_serve), ended by a close past CLOSE_LIMIT
        self.directory = None
        self.helper = None
        self.sockets = ()
        self.env = {}
        self._keep = False
        self._lock = None

    async def _ssh(self, argv):
        return await asyncio.create_subprocess_exec(*argv, stdin=asyncio.subprocess.PIPE,
                                                    stdout=asyncio.subprocess.PIPE, start_new_session=True)

    async def _serve(self, service, reader, writer):
        proc = None
        repository = "?"
        host = "github.com"
        result = "refused"
        why = None          # what ended the connection before ssh said anything: told to the AI's git (git_error)
        answered = False    # ssh wrote at least one byte to the AI's git
        try:
            line = await reader.readuntil(b"\n")
            asked = line.decode(errors="replace").strip()[:512]
            if asked.startswith("@"):
                host = "?"      # a host the walled side named: logged by name only once it is the route's
            try:
                route, repository = split_request(asked, self.route)
            except ValueError as error:
                why = f"refused: {error}"
                raise
            if route is not None:
                host = route.host
            proc = await self._spawn(ssh_argv(self.alias, repository, service, route))
            self._procs.add(proc)

            async def inbound():
                while chunk := await reader.read(65536):
                    proc.stdin.write(chunk)
                    await proc.stdin.drain()
                proc.stdin.close()

            async def outbound():
                nonlocal answered
                while chunk := await proc.stdout.read(65536):
                    answered = True
                    writer.write(chunk)
                    await writer.drain()

            up = asyncio.ensure_future(inbound())
            await outbound()
            up.cancel()
            await asyncio.gather(up, return_exceptions=True)
            await proc.wait()
            result = f"exit {proc.returncode}"
            if not answered:
                why = f"the git host's ssh ended with {result} before any answer"
        except (OSError, ConnectionError, ValueError, asyncio.IncompleteReadError, asyncio.LimitOverrunError):
            why = why or "the connection to the git host failed"
        finally:
            if proc and proc.returncode is None:
                try:
                    proc.kill()
                except ProcessLookupError:
                    pass
                await proc.wait()
            self._procs.discard(proc)
            if why and not answered:
                try:
                    writer.write(git_error(why))
                except (OSError, ConnectionError):
                    pass
            writer.close()
            log(self.ai, "git", f"{host}/{repository}", service, result)

    def _stable(self):
        """The grant's directory for this login and AI, the same every turn and across driver restarts, so a path the AI
        saw before (an ext:: URL kept in a remote, a script) still names the helper and the sockets: /var/tmp/
        nexus-git-<uid>-<ai>, a directory of this login's, mode 0700, never a link. None when it cannot be held (another
        driver of the same AI holds it, or something else is there): then a fresh directory serves this turn alone."""
        if not STABLE_NAME.fullmatch(self.ai or ""):
            return None
        path = Path(self._base).resolve() / f"nexus-git-{os.getuid()}-{self.ai}"
        lock = None
        try:
            lock = os.open(f"{path}.lock", os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW, 0o600)
            info = os.fstat(lock)
            if info.st_uid != os.getuid() or not stat.S_ISREG(info.st_mode):
                raise OSError("not this login's lock")
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            try:
                os.mkdir(path, 0o700)
            except FileExistsError:
                pass
            info = os.lstat(path)
            if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
                raise OSError("not this login's grant directory")
        except OSError:
            if lock is not None:
                os.close(lock)
            return None
        self._lock = lock
        return path

    def _helper(self):
        """The login's own helper directory, /var/tmp/nexus-git-<uid>: git-connect alone, the same for every turn of
        every AI of this login and never removed, so every URL can name it (git_env). A directory of this login's, mode
        0700, never a link; the sandboxes read it and never write it. The copy is replaced whole each turn (identical
        bytes, so drivers at once need no lock). None when it cannot be held: the URL then names the grant directory."""
        path = Path(self._base).resolve() / f"nexus-git-{os.getuid()}"
        try:
            try:
                os.mkdir(path, 0o700)
            except FileExistsError:
                pass
            info = os.lstat(path)
            if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
                return None
            _install_helper(path)
        except OSError:
            return None
        return path

    async def __aenter__(self):
        stable = self._stable()
        self.directory = stable or Path(tempfile.mkdtemp(prefix="nexus-git-", dir=self._base)).resolve()
        self._keep = stable is not None
        # The grant directory keeps a copy too, for a URL kept before every URL named the login's helper. The sockets'
        # names are cleared for this turn's bind; what the sandbox left there is never followed.
        for service in SERVICES:
            path = self.directory / service
            if path.is_dir() and not path.is_symlink():
                shutil.rmtree(path)
            else:
                path.unlink(missing_ok=True)
        _install_helper(self.directory)
        self.helper = self._helper()
        sockets = []
        for service in SERVICES:
            path = self.directory / service
            server = await asyncio.start_unix_server(lambda r, w, s=service: self._serve(s, r, w), str(path))
            self._servers.append(server)
            sockets.append(path)
        self.sockets = tuple(sockets)
        self.env = git_env(self.directory, self.helper, self.route)
        return self

    async def __aexit__(self, *exc):
        for server in self._servers:
            server.close()
        try:
            await asyncio.wait_for(asyncio.gather(*(server.wait_closed() for server in self._servers)), CLOSE_LIMIT)
        except TimeoutError:
            live = [proc for proc in self._procs if proc.returncode is None]
            log(self.ai, "git", "github.com", "close", f"{len(live)} connection(s) still open {CLOSE_LIMIT:g} s after the "
                "grant closed, their ssh to github.com not ended: killed")
            for proc in live:
                try:
                    proc.kill()     # its handler then ends as any does (_serve), with its own log line
                except ProcessLookupError:
                    pass
        self._servers = []
        if self.directory and self._keep:
            # The directory and its helper stay for the next turn's grant; the sockets go with this one.
            for path in self.sockets:
                try:
                    os.unlink(path)
                except OSError:
                    pass
        elif self.directory:
            shutil.rmtree(self.directory, ignore_errors=True)
        if self._lock is not None:
            os.close(self._lock)
            self._lock = None
