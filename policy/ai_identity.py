"""Resolve a configured AI's registry row and tracked home documents at driver start."""
import errno
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys

MAX_CONTEXT = 256 * 1024
IDENTIFIER = re.compile(r"[a-zA-Z0-9][a-zA-Z0-9._:/-]{0,127}")


class HomeUnreadable(ValueError):
    """The AI's home checkout cannot be listed, said in words (readable_home), with its path and the errno, which a
    check reports (check "home")."""

    def __init__(self, path, error, words):
        super().__init__(f"{words} ({error.strerror or error})")
        self.path = path
        self.errno = error.errno


# What a command's own words may hold that a refusal never repeats: a URL's user and password, the value given to a
# password, secret, token or key, an address, and any run long enough to be a token or key (as
# drivers/rpc/nexus_rpc/driver.py redacted). A path keeps its words: '/' does not join a run here.
_CREDENTIALS = (
    (re.compile(r"(\b[a-z][a-z0-9+.-]*://)\S*@", re.I), r"\1[redacted]@"),
    (re.compile(r"(\b\w*(?:password|passwd|pwd|secret|token|api_?key)\w*\s*[=:]\s*)(\"[^\"]*\"|'[^']*'|[^\s;,&]+)", re.I),
     r"\1[redacted]"),
    (re.compile(r"[^\s\"'<>(),;:/\[\]]+@[^\s\"'<>(),;:/]+"), "[email]"),
    (re.compile(r"[A-Za-z0-9_\-+=.~]{24,}"), "[redacted]"),
)


def redacted(text):
    """A command's own words for a refusal: one line of at most 200 characters, every credential replaced."""
    line = " ".join(str(text or "").split())
    for pattern, instead in _CREDENTIALS:
        line = pattern.sub(instead, line)
    return line[:200]


def first_line(stderr):
    return next((line.strip() for line in stderr.decode("utf-8", "replace").splitlines() if line.strip()), "")


def run_command(argv):
    """The finished command. One that does not answer is said without its arguments, which can name a store."""
    try:
        return subprocess.run(argv, stdin=subprocess.DEVNULL, capture_output=True, timeout=10)
    except subprocess.TimeoutExpired:
        raise ValueError(f"{Path(argv[0]).name} did not answer within 10 s") from None


def output(argv):
    run = run_command(argv)
    if run.returncode:
        why = redacted(first_line(run.stderr))
        raise ValueError(f"{Path(argv[0]).name} could not read the configured AI definition or home revision"
                         + (f": {why}" if why else ""))
    return run.stdout


# nova-config's refusals when its registry's database does not answer (its cmd/nova-config store errors):
# "cannot reach postgres at HOST:PORT (SOURCE): REASON; ..." and "postgres refused the login for ROLE: ...".
_REGISTRY_UNREACHED = re.compile(r"cannot reach postgres at ([A-Za-z0-9._:\[\]-]{1,200}) \([^)]*\): ([^;]{1,200})")
_REGISTRY_LOGIN = re.compile(r"postgres refused the login for ([A-Za-z0-9._-]{1,63})\b")


def registry_refusal(program, stderr):
    """Why nova-config could not read the registry, and what mends it, from its stderr."""
    line = first_line(stderr)
    unreached = _REGISTRY_UNREACHED.search(line)
    if unreached:
        where, reason = unreached[1], unreached[2].strip()
        if reason == "connection refused":
            return f"the nova-config registry at {where} refused the connection: start PostgreSQL"
        return (f"the nova-config registry at {where} cannot be reached ({redacted(reason)}): check that its machine "
                "is up and PostgreSQL runs there")
    login = _REGISTRY_LOGIN.search(line)
    if login:
        return f"the nova-config registry refused the login of {login[1]}: check the password nova-config is given"
    why = redacted(line)
    return f"{program} could not read the AI registry" + (f": {why}" if why else "")


def readable_home(name, home):
    """Say in words why an AI's home cannot be read, before git reports only that it failed."""
    try:
        os.listdir(home)
    except PermissionError as error:
        if error.errno == errno.EPERM and sys.platform == "darwin":
            raise HomeUnreadable(home, error,
                f"{name}'s home folder ({home}) can't be read: macOS hasn't given nexus-server access to that "
                "drive or folder. Grant Full Disk Access to nexus-server in System Settings, Privacy & Security, "
                f"or move {name}'s home to a folder nexus-server can read.") from None
        raise HomeUnreadable(home, error,
            f"{name}'s home folder ({home}) can't be read: its permissions keep out the user nexus-server runs as. "
            f"Give that user read access to it, or move {name}'s home to a folder that user can read.") from None
    except FileNotFoundError as error:
        raise HomeUnreadable(home, error, f"{name}'s home folder ({home}) does not exist. Check the drive it is on "
                             f"is mounted, or correct {name}'s home in nova-config.") from None
    except NotADirectoryError as error:
        raise HomeUnreadable(home, error,
                             f"{name}'s home ({home}) is not a folder. Correct {name}'s home in nova-config.") from None
    except OSError as error:
        raise HomeUnreadable(home, error, f"{name}'s home folder ({home}) can't be read") from None


def committed_home_file(git, revision, filename):
    """The file as committed at revision, never the working tree's copy, which the AI can change (and a link or a
    rename in it could point anywhere) after the commit was checked."""
    blob = f"{revision}:{filename}"
    if int(output([*git, "cat-file", "-s", blob]).decode().strip()) > MAX_CONTEXT:
        raise ValueError(f"{filename} exceeds the startup context limit")
    return output([*git, "cat-file", "blob", blob]).decode("utf-8")


def registry_items(config, *arguments):
    if not isinstance(config, dict):
        raise ValueError("identities.json must be an object")
    command = config.get("nova_config", ["nova-config"])
    if not isinstance(command, list) or not command or not all(isinstance(v, str) and v for v in command):
        raise ValueError("nova_config must be a program and its arguments")
    # nova-config names its registry rows "friend"; the word stays only at this boundary.
    run = run_command([command[0], "friend", *arguments, "--json", *command[1:]])
    if run.returncode:
        raise ValueError(registry_refusal(Path(command[0]).name, run.stderr))
    response = json.loads(run.stdout)
    if (not isinstance(response, dict) or not isinstance(response.get("result"), dict)
            or response["result"].get("status") != "ok" or not isinstance(response.get("items"), list)):
        raise ValueError("nova-config could not read the AI registry")
    return response["items"]


def bus_endpoint(address):
    if address == "":
        return ""
    if (not isinstance(address, str) or not re.fullmatch(r"127[.]0[.]0[.]1:[1-9][0-9]{0,4}", address)
            or int(address.rsplit(":", 1)[1]) > 65535):
        raise ValueError("startup.bus_listener must be 127.0.0.1:<port> with port 1 through 65535")
    return address


def native_bus_endpoint(startup):
    address = bus_endpoint(startup.get("bus_listener", ""))
    if not address:
        raise ValueError("startup.bus_owner requires startup.bus_listener for that AI")
    return address


def bus_owner(startup):
    owner = startup.get("bus_owner", "")
    if owner not in ("", "nexus-server"):
        raise ValueError("startup.bus_owner must be nexus-server or omitted")
    if owner:
        native_bus_endpoint(startup)
    return owner


def bus_roster(config, include_policy=False):
    roster = []
    names = set()
    for item in registry_items(config, "list"):
        if not isinstance(item, dict) or not isinstance(item.get("kind"), str):
            raise ValueError("nova-config returned an invalid AI registry item")
        # nova-config's row kind is "friend"; the word stays only at this boundary.
        if item["kind"] != "friend":
            continue
        row = item.get("fields")
        if not isinstance(row, dict) or not isinstance(row.get("enabled"), bool):
            raise ValueError("nova-config returned invalid AI registry fields")
        if not row["enabled"]:
            continue
        name, harness = row.get("name"), row.get("harness")
        if (not isinstance(name, str) or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", name)
                or not isinstance(harness, str) or not IDENTIFIER.fullmatch(harness)):
            raise ValueError("invalid AI name or harness in the message bus roster")
        if name in names:
            raise ValueError("nova-config returned duplicate enabled rows for one AI")
        names.add(name)
        startup = row.get("startup")
        if startup is None:
            startup = {}
        if not isinstance(startup, dict):
            raise ValueError("the AI registry startup field must be an object")
        address = native_bus_endpoint(startup) if startup.get("bus_owner") == "nexus-server" else ""
        row = (name, harness, address)
        if include_policy:
            mode = startup.get("no_sandbox", False)
            if type(mode) is not bool:
                raise ValueError("invalid no_sandbox registry setting")
            row += ("no-sandbox" if mode else "sandbox",)
        roster.append(row)
    return roster


def bus_grants(config):
    return [row for row in bus_roster(config) if row[2]]


# ---------------------------------------------------------------------------------------------------------------------
# Each AI's own git identity (docs/accounts.md, "An AI's git identity"). Every AI's harness runs as the server's login,
# so git would take that login's identity, the person's own, for every commit an AI makes (owner, 2026-12-14:
# "everybody gets their own identity on git"). The launcher gives each driver these four variables, which git takes
# over every config file and a `-c` on the command line, and each driver gives them to the AI's commands, walled or
# admin (tests/driver/git_identity_cases.json).
GIT_IDENTITY_VARIABLES = ("GIT_AUTHOR_NAME", "GIT_AUTHOR_EMAIL", "GIT_COMMITTER_NAME", "GIT_COMMITTER_EMAIL")
# An AI with no startup.git_email is <name>@ this domain; with no startup.git_name, its name capitalised.
GIT_DEFAULT_DOMAIN = "robotgamedevelopers.ai"
_GIT_LABEL = r"[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?"
_GIT_EMAIL = re.compile(r"[A-Za-z0-9_%+-]+(?:[.][A-Za-z0-9_%+-]+)*@" + _GIT_LABEL + r"(?:[.]" + _GIT_LABEL + r")+")
# The commit guard's rules (tools/config/guardraw.go parseRules), where nova-fleet's commit-guard reads them: the
# push-guard play's file in the login's ~/.config/nova-fleet, and the server's fleet-config directory (nexus_config
# fleet commit-guard). Each "person <address>" line names an address no AI may commit under.
COMMIT_GUARD_RULES = (".config/nova-fleet/commit-guard", ".nexus/server/fleet-config/commit-guard")


def guard_address(address):
    """An address as the commit guard compares it (guardraw.go normalAddress): lower case, no whitespace anywhere."""
    return "".join(c for c in address.lower() if not c.isspace())


def default_git_identity(name):
    return name[:1].upper() + name[1:], f"{name.lower()}@{GIT_DEFAULT_DOMAIN}"


def git_identity(name, startup):
    """(git name, git email) for the AI `name` from its registry row's startup: startup.git_name and startup.git_email
    when given, else the defaults. A value git would misread or a mail server refuse raises ValueError, naming it."""
    default_name, default_email = default_git_identity(name)
    startup = startup if isinstance(startup, dict) else {}
    git_name = startup.get("git_name", default_name)
    git_email = startup.get("git_email", default_email)
    if (not isinstance(git_name, str) or not git_name.strip() or git_name != git_name.strip() or len(git_name) > 128
            or any(c in "<>" or not c.isprintable() for c in git_name)):
        raise ValueError(f"{name}: startup.git_name must be a name of 1 to 128 printable characters with no < or > "
                         "and no space at either end")
    if not isinstance(git_email, str) or len(git_email) > 254 or not _GIT_EMAIL.fullmatch(git_email):
        raise ValueError(f"{name}: startup.git_email must be a plain address, local@domain.tld, with no name, brackets "
                         f"or spaces: {str(git_email)[:80]!r}")
    return git_name, git_email


def guarded_people(home=None):
    """The person addresses the commit guard refuses an AI's commit under (COMMIT_GUARD_RULES), as it compares them.
    A rules file that is missing adds none; one another user owns or could change, or that does not read, refuses, as
    the guard itself does (tools/config/guard.go readGuardRules)."""
    home = Path(home or Path.home())
    people = set()
    for relative in COMMIT_GUARD_RULES:
        path = home / relative
        try:
            fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
        except FileNotFoundError:
            continue
        except OSError as error:
            raise ValueError(f"the commit guard's rules {path} could not be opened ({error.strerror or error})")
        with os.fdopen(fd, "rb") as stream:
            info = os.fstat(fd)
            if (not stat.S_ISREG(info.st_mode) or info.st_size > 65536 or info.st_mode & 0o022
                    or info.st_uid != os.geteuid()):
                raise ValueError(f"the commit guard's rules {path} must be a regular file of this user's, at most "
                                 "64 KiB, that no one else can change")
            try:
                text = stream.read(65537).decode("utf-8")
            except UnicodeDecodeError:
                raise ValueError(f"the commit guard's rules {path} are not UTF-8 text")
        for line in text.split("\n"):
            kind, _, value = line.strip().partition(" ")
            if kind == "person" and value.strip():
                people.add(guard_address(value))
    return people


def check_git_identity(config, name, startup, rows=None, guarded=None):
    """The AI's own git identity, refused when its address is malformed (git_identity), is another registry AI's, or is
    a person's the commit guard names (guarded_people): an AI committing under it would be refused at its push, or
    would speak as someone else. Every row of the registry counts, enabled or not, since an address stays its AI's."""
    git_name, git_email = git_identity(name, startup)
    mine = guard_address(git_email)
    if mine in (guarded_people() if guarded is None else guarded):
        raise ValueError(f"{name}: startup.git_email {git_email} is a person's address the commit guard protects; "
                         "an AI commits under its own address")
    for item in registry_items(config, "list") if rows is None else rows:
        fields = item.get("fields") if isinstance(item, dict) and item.get("kind") == "friend" else None
        other = fields.get("name") if isinstance(fields, dict) else None
        if not isinstance(other, str) or other == name or not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", other):
            continue
        try:
            _, theirs = git_identity(other, fields.get("startup"))
        except ValueError:
            continue  # its own start refuses it, with its own reason
        if guard_address(theirs) == mine:
            raise ValueError(f"{name}: startup.git_email {git_email} is also {other}'s; each AI commits under an "
                             "address of its own")
    return git_name, git_email


def git_identity_env(git_name, git_email):
    """The four variables that give git this identity, as author and committer."""
    return dict(zip(GIT_IDENTITY_VARIABLES, (git_name, git_email, git_name, git_email)))


# The floor no configured directory reaches (wall_floor.py, generated from wall_floor.txt, the one list every layer
# takes): the ssh keys, nexus's own state, nova-bus's settings, the keychains and the person's other logins and
# credential files, each under HOME.
from wall_floor import FLOOR  # noqa: E402

# The directories an AI's tools write, from the server (src/server/drivers.cpp wallEnv) and then from this launcher for
# the driver: colon-joined.
WRITERS_VARIABLE = "NEXUS_AI_WRITERS"


def _fold(path):
    """A path as compared with the floor and the writers: on macOS, whose file systems ignore case by default, in one
    case (~/.SSH is ~/.ssh). A fold only ever refuses more."""
    return path.lower() if sys.platform == "darwin" else path


def _under(path, root):
    path, root = _fold(path), _fold(root)
    return path == root or root == "/" or path.startswith(root.rstrip("/") + "/")


def real_path(path):
    """The path as the file system names it: every link resolved and, on macOS, each component in the case it has on
    disk (F_GETPATH on the directory opened), where os.path.realpath keeps the case it was given."""
    real = os.path.realpath(path)
    if sys.platform == "darwin":
        import fcntl
        try:
            fd = os.open(real, os.O_RDONLY | getattr(os, "O_DIRECTORY", 0))
        except OSError:
            return real
        try:
            named = fcntl.fcntl(fd, fcntl.F_GETPATH, bytes(1024)).split(b"\0", 1)[0].decode()
            return named or real
        except OSError:
            return real
        finally:
            os.close(fd)
    return real


def write_grants(config, environ=None):
    """The one list of directories an AI's tools write, where a configured directory strictly inside one could be
    renamed and a link put in its place by that AI: what the server names (WRITERS_VARIABLE: each AI's directory in
    ais.json, its instances', the temporary directories), and each registry row's home checkout and writable_dirs. With
    no list from the server (a launcher run by hand), the temporary directories stand in for its part. Each as given
    and as it resolves."""
    environ = os.environ if environ is None else environ
    out = set()
    def add(path):
        if isinstance(path, str) and os.path.isabs(path) and path != "/":
            out.add(os.path.normpath(path))
            out.add(os.path.realpath(path))
    for item in registry_items(config, "list"):
        fields = item.get("fields") if isinstance(item, dict) else None
        startup = fields.get("startup") if isinstance(fields, dict) else None
        if not isinstance(startup, dict):
            continue
        add(startup.get("home"))
        for d in startup.get("writable_dirs") or []:
            add(d)
    server = environ.get(WRITERS_VARIABLE)
    for p in (server.split(":") if server is not None else [environ.get("TMPDIR"), "/tmp", "/private/tmp"]):
        add(p)
    out.discard("/")
    return out


def directory_refusal(path, grants, home=None):
    """Why a configured readable or writable directory is refused, or "" when it is not. The wall grants a directory by
    its name and every layer under it resolves the name, so a link anywhere in it would grant the link's target (~/.ssh,
    ~/Documents, another AI's directory): it must be a directory that is its own real path (real_path: on macOS in the
    case it has on disk too). Never the home directory or above it, nor on the floor (FLOOR), as given or as it
    resolves. Never strictly inside a directory some AI writes (write_grants), whose writer could swap it for a link
    after this check. Never one holding ':', which separates the writers list (WRITERS_VARIABLE) and the wall's lists:
    the server refuses it by the same words (src/policy/host.cpp configuredDirRefusal), so a driver started by hand
    cannot be granted what the server's would not."""
    if ":" in path:
        return "is not a plain absolute path"
    if not os.path.isabs(path) or not os.path.isdir(path):
        return "is not an existing directory"
    real = real_path(path)
    if real != path:
        return (f"is not its own real path (it is {real}): a link in it would grant whatever it names; name the "
                "directory itself, by its real path")
    home = home if home is not None else os.environ.get("HOME", "")
    homes = {h for h in (os.path.normpath(home), os.path.realpath(home)) if os.path.isabs(home) and h != "/"}
    for h in homes:
        if _under(h, real):
            return "is the home directory or holds it"
        for store in FLOOR:
            place = h + "/" + store
            if _under(real, place) or _under(place, real):
                return f"is, holds or is inside ~/{store}, which no AI's wall reaches"
    for g in sorted(grants):
        if _fold(real) != _fold(g) and _under(real, g):
            return (f"is inside {g}, a directory an AI writes, which could rename it and put a link in its place; "
                    "give a directory no AI writes the parent of")
    return ""


def resolve(config, name, harness=None, writers=None, guarded=None):
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}", name):
        raise ValueError("invalid AI name")
    items = registry_items(config, "show", name)
    # nova-config's row kind is "friend"; the word stays only at this boundary.
    if len(items) != 1 or items[0].get("kind") != "friend":
        raise ValueError(f"nova-config returned no unique definition for {name}")
    row = items[0]["fields"]
    if row.get("name") != name or row.get("enabled") is not True:
        raise ValueError(f"{name} is missing or disabled in nova-config")
    route = row.get("harness")
    model = row.get("model", "")
    if not isinstance(route, str) or not IDENTIFIER.fullmatch(route) or not isinstance(model, str) or (model and not IDENTIFIER.fullmatch(model)):
        raise ValueError(f"invalid harness or model in the nova-config definition for {name}")
    if harness is not None and harness != route:
        raise ValueError(f"{name} uses the {route} harness in nova-config; the configured driver is {harness}")
    spec = row.get("startup")
    if not isinstance(spec, dict) or not spec:
        raise ValueError(f"no startup definition for {name} in nova-config")
    # Retired: no sandbox is ais.json's "admin", given by the server as --no-sandbox. Still read, so a row that
    # names it is not refused, and it grants nothing.
    no_sandbox = spec.get("no_sandbox", False)
    if type(no_sandbox) is not bool:
        raise ValueError("no_sandbox must be boolean")
    home = spec.get("home")
    files = spec.get("files")
    prefix = spec.get("prefix")
    if not isinstance(home, str) or not Path(home).is_absolute() or not isinstance(prefix, str) or not prefix.strip():
        raise ValueError(f"{name} needs an absolute home checkout and startup prefix")
    if not isinstance(files, list) or not 1 <= len(files) <= 32:
        raise ValueError(f"{name} needs an ordered list of home files")
    readable_home(name, home)
    git = ["git", "-C", home]
    if Path(output([*git, "rev-parse", "--show-toplevel"]).decode().strip()).resolve() != Path(home).resolve():
        raise ValueError(f"{name}'s home must be the root of its checkout")
    revision = output([*git, "rev-parse", "--verify", "HEAD^{commit}"]).decode().strip()
    definition = {k: row[k] for k in ("name", "harness", "model", "pronouns", "note") if k in row}
    # Names nova-config's own record ("nova-config friend"), so the word stays at this boundary.
    # One path for one home (docs/one-home.md): the checkout by its real path, which the AI's tools and the harness
    # show (the harness resolves its working directory), and the configured spelling beside it only when a link makes
    # it another name for the same folder, so the opening and the AI's own files that use either agree.
    real = str(Path(home).resolve())
    named = f"Home checkout: {real}" + ("" if real == home.rstrip("/") else f" (the same folder as {home}, a link to it)")
    pieces = [prefix, named, "nova-config friend: " + json.dumps(definition, ensure_ascii=False)]
    for filename in files:
        if not isinstance(filename, str) or not all(re.fullmatch(r"[\w.-]+", p) and p not in (".", "..")
                                                    for p in filename.split("/")):
            raise ValueError("home files must be relative paths inside the checkout")
        entry = output([*git, "ls-tree", "-z", revision, "--", filename])
        if not entry.startswith((b"100644 blob ", b"100755 blob ")):
            raise ValueError(f"{name}: {filename} is not a committed regular file")
        contents = committed_home_file(git, revision, filename)
        if not contents.strip() or "\x00" in contents:
            raise ValueError(f"{name}: {filename} must contain UTF-8 text")
        pieces.append(f"# {filename}\n\n{contents}")
        if sum(len(piece.encode()) + 2 for piece in pieces) > MAX_CONTEXT:
            raise ValueError(f"{name}'s startup context exceeds {MAX_CONTEXT} bytes")
    grants = writers
    def directories(key):
        nonlocal grants
        roots = spec.get(key, [])
        if not isinstance(roots, list) or any(not isinstance(d, str) or not os.path.isabs(d) or
                os.path.normpath(d) != d or d == "/" or any(c in d for c in "\x00\r\n*?[]") for d in roots):
            raise ValueError(f"{name}: {key} must be a list of absolute directories")
        if roots and grants is None:
            grants = write_grants(config)
        for d in roots:
            refused = directory_refusal(d, grants)
            if refused:
                raise ValueError(f"{name}: {key}: {d} {refused}")
        return roots
    prompt = "\n\n".join(pieces)
    git_name, git_email = check_git_identity(config, name, spec, guarded=guarded)
    return prompt, {"git_name": git_name, "git_email": git_email, "no_sandbox": no_sandbox, "ai": name, "harness": route, "model": model, "home": home,
                    "repository": spec.get("repository", ""), "pronouns": row.get("pronouns", ""),
                    "writable_dirs": directories("writable_dirs"), "readable_dirs": directories("readable_dirs"),
                    "bus_listener": bus_endpoint(spec.get("bus_listener", "")), "bus_owner": bus_owner(spec),
                    "github_ssh_alias": spec.get("github_ssh_alias", ""), "revision": revision, "files": files,
                    "sha256": hashlib.sha256(prompt.encode()).hexdigest()}
