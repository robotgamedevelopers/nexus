"""Resolve a configured AI's registry row and tracked home documents at driver start."""
import errno
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import unicodedata

MAX_CONTEXT = 256 * 1024
IDENTIFIER = re.compile(r"[a-zA-Z0-9][a-zA-Z0-9._:/-]{0,127}")


class HomeUnreadable(ValueError):
    """The AI's home checkout cannot be listed, said in words (readable_home), with its path and the errno, which a
    check reports (check "home")."""

    def __init__(self, path, error, words):
        super().__init__(f"{words} ({error.strerror or error})")
        self.path = path
        self.errno = error.errno


def output(argv):
    run = subprocess.run(argv, stdin=subprocess.DEVNULL, capture_output=True, timeout=10)
    if run.returncode:
        raise ValueError(f"{Path(argv[0]).name} could not read the configured AI definition or home revision")
    return run.stdout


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
    response = json.loads(output([command[0], "friend", *arguments, "--json", *command[1:]]))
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


# The floor no configured directory reaches (wall_floor.py, generated from wall_floor.txt, the one list every layer
# takes): the ssh keys, nexus's own state, nova-bus's settings, the keychains and the person's other logins and
# credential files, each under HOME.
from wall_floor import FLOOR  # noqa: E402

# The directories an AI's tools write, from the server (src/server/drivers.cpp wallEnv) and then from this launcher for
# the driver: colon-joined.
WRITERS_VARIABLE = "NEXUS_AI_WRITERS"
# The part of the list that is not the AI's own (Writers.others), handed on to the driver beside it.
OTHERS_VARIABLE = "NEXUS_AI_OTHER_WRITERS"
# The part of the server's list that is the driver's own (what its own drivers-file line gives it to write), a JSON
# array from the server (src/policy/host.h kAIOwnWritersVariable).
OWN_WRITERS_VARIABLE = "NEXUS_AI_OWN_WRITERS"
# The driver's own directory and temporary one, only where no other AI names them (src/policy/host.h
# kAIOwnDirsVariable): a JSON array from the server.
OWN_DIRS_VARIABLE = "NEXUS_AI_OWN_DIRS"


def _json_paths(value):
    """A JSON array of paths, or None when `value` is not one."""
    try:
        items = json.loads(value) if value else None
    except ValueError:
        return None
    return items if isinstance(items, list) and all(isinstance(p, str) for p in items) else None


def _fold(path):
    """A path as compared with the floor and the writers: in Unicode's NFC (é one way or the other), and on macOS,
    whose file systems ignore case by default, in one case (~/.SSH is ~/.ssh). A fold only ever refuses more."""
    path = unicodedata.normalize("NFC", str(path))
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


class Writers(set):
    """The one list of directories an AI's tools write (a set of paths, each as given and as it resolves), with
    `others`: the part that is not the AI's own (another AI's home, writable_dirs or directory, the temporary
    directories but its own), which a directory it writes must not be or hold."""
    others = frozenset()
    # What its own drivers-file line gives it to write: among the others, which a directory it writes may be, never hold.
    own_line = frozenset()
    # False when the server named no list (a launcher run by hand): then no configured directory is granted.
    complete = True


def write_grants(config, environ=None, name=None, cwd=None):
    """The one list of directories an AI's tools write, where a configured directory strictly inside one could be
    renamed and a link put in its place by that AI: what the server names (WRITERS_VARIABLE: each AI's directory in
    ais.json, its instances', the temporary directories, the nova-reserve ledger, the drivers file's lines' write
    directories), and each registry row's home checkout and writable_dirs. With no list from the server (a launcher run
    by hand), `complete` is False and no configured directory is granted: nothing stands in for the server's part.
    Each as given and as it resolves. `others` leaves out what is the AI `name`'s own, compared normalized and folded,
    only where no other AI or source names the same directory: the server's NEXUS_AI_OWN_DIRS (its directory and
    temporary one) and its registry home; its own registry writable_dirs are never another's unless another row names
    them. What its own drivers-file line gives it to write (OWN_WRITERS_VARIABLE, from the server, less any another
    registry row names) stays among the others, and a directory it writes may be
    one (`own_line`: it writes them already) but never hold one, since the other AIs on its line open them by name
    (models/ConfiguredDirs.tla, LineRule "is"). Every writer,
    its own included, still counts for "strictly inside": another AI on its line, or on its registry row's
    directories, could rename the directory inside it."""
    environ = os.environ if environ is None else environ
    out, others = Writers(), set()
    def forms(path):
        if isinstance(path, str) and os.path.isabs(path) and path != "/":
            return {os.path.normpath(path), os.path.realpath(path), real_path(path)}
        return set()
    def keys(paths):
        """Each path folded (case on macOS, Unicode NFC): for denying own-ness, which only ever refuses more."""
        return {_fold(os.path.normpath(p)) for p in paths}
    def exact(paths):
        """Each path as it is, normalized but never folded: for granting own-ness, which must not widen."""
        return {os.path.normpath(p) for p in paths}
    # What the server names as this driver's own (NEXUS_AI_OWN_DIRS: its directory and temporary one, only where no
    # other AI names them) and its own line's directories (NEXUS_AI_OWN_WRITERS).
    own_dirs, own_line = set(), set()
    for p in _json_paths(environ.get(OWN_DIRS_VARIABLE)) or ():
        own_dirs |= forms(p)
    for p in _json_paths(environ.get(OWN_WRITERS_VARIABLE)) or ():
        own_line |= forms(p)
    other_rows, my_home = set(), set()
    for item in registry_items(config, "list"):
        fields = item.get("fields") if isinstance(item, dict) else None
        startup = fields.get("startup") if isinstance(fields, dict) else None
        if not isinstance(startup, dict):
            continue
        row = forms(startup.get("home"))
        for d in startup.get("writable_dirs") or []:
            row |= forms(d)
        out |= row
        if name is not None and fields.get("name") == name:
            my_home = forms(startup.get("home"))
        else:
            other_rows |= row
    server = server_writers(environ)
    server_others = set()
    for p in server or ():
        f = forms(p)
        out |= f
        # Own only by the very same path (unfolded): on Linux two directories differing in Unicode normalization or
        # case are two, and folding here would take another AI's for this one's. Folding is for refusing only.
        if not exact(f) & exact(own_dirs):
            server_others |= f
    # Its own, which a directory it writes may be or hold, only where no other AI or source names the same directory
    # (models/ConfiguredDirs.tla, OwnDirRule "unique"): the server's own directories, and its registry home unless
    # another row or the server's others name it too.
    # The server names its own directories against what it knows; the registry's rows it cannot know: one another AI's
    # row names (its home, its writable_dirs) is that AI's too, never this one's own alone.
    mine = {d for d in own_dirs if _fold(os.path.normpath(d)) not in keys(other_rows)}
    if not keys(my_home) & keys(other_rows | server_others):
        mine |= my_home
    others = {o for o in other_rows | server_others if os.path.normpath(o) not in exact(mine)}
    # Its own line's directories, less any another AI's registry row names: those it may be, never hold.
    own_line = {o for o in own_line if _fold(os.path.normpath(o)) not in keys(other_rows)}
    out.discard("/")
    out.others = frozenset(others - {"/"})
    out.own_line = frozenset(own_line)
    out.complete = server is not None
    return out


# The host's nova-reserve ledger, which every walled shell writes (src/policy/host.h kNovaReserveDir).
NOVA_RESERVE_DIR = "/var/tmp/nova-reserve"


def server_writers(environ=None):
    """The server's part of the list (WRITERS_VARIABLE, a JSON array of paths, which loses none to a separator), or
    None when it named none (a launcher run by hand): then no configured directory is granted, rather than a partial
    list being taken for the whole. A list that is not a JSON array of strings is refused, never read as empty."""
    environ = os.environ if environ is None else environ
    value = environ.get(WRITERS_VARIABLE)
    if value is None:
        return None
    try:
        items = json.loads(value)
    except ValueError:
        items = None
    if not isinstance(items, list) or not all(isinstance(p, str) for p in items):
        raise ValueError(f"{WRITERS_VARIABLE} is not a JSON array of paths")
    return items





def directory_refusal(path, grants, home=None, for_write=False):
    """Why a configured readable or writable directory is refused, or "" when it is not. The wall grants a directory by
    its name and every layer under it resolves the name, so a link anywhere in it would grant the link's target (~/.ssh,
    ~/Documents, another AI's directory): it must be a directory that is its own real path (real_path: on macOS in the
    case it has on disk too). Never the home directory or above it, nor on the floor (FLOOR), as given or as it
    resolves. Never strictly inside a directory some AI writes (write_grants), whose writer could swap it for a link
    after this check."""
    if not getattr(grants, "complete", True):
        return (f"is not granted: the server named no list of the directories AIs write ({WRITERS_VARIABLE}), so none "
                "can be checked; start the AI from nexus-server")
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
    # A directory written is never another AI's writer, nor holds one: this AI could rename that one and put a link in
    # its place (the work root holding another AI's directory, a volume holding its registry home).
    # Its own line's directory it may be: the very same path, never one that only folds to it.
    own_line = {os.path.normpath(o) for o in getattr(grants, "own_line", ())}
    for g in sorted(getattr(grants, "others", grants)) if for_write else ():
        if _under(g, real) and not (os.path.normpath(g) == real and real in own_line):
            return (f"{'is' if _fold(g) == _fold(real) else 'holds'} {g}, a directory another AI writes, which this AI "
                    "could then rename and put a link in its place")
    return ""


def resolve(config, name, harness=None, writers=None, cwd=None, check_dirs=True):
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
        # Not checked for a driver that is given none (the admin's, --no-sandbox, or the identity shown): what it is not
        # given cannot hurt, and a check that fails must never keep the admin from starting.
        if not check_dirs:
            return roots
        if roots and grants is None:
            grants = write_grants(config, name=name, cwd=cwd)
        for d in roots:
            refused = directory_refusal(d, grants, for_write=key == "writable_dirs")
            if refused:
                raise ValueError(f"{name}: nova-config's startup.{key}: {d} {refused}")
        return roots
    prompt = "\n\n".join(pieces)
    return prompt, {"no_sandbox": no_sandbox, "ai": name, "harness": route, "model": model, "home": home,
                    "repository": spec.get("repository", ""), "pronouns": row.get("pronouns", ""),
                    "writable_dirs": directories("writable_dirs"), "readable_dirs": directories("readable_dirs"),
                    "bus_listener": bus_endpoint(spec.get("bus_listener", "")), "bus_owner": bus_owner(spec),
                    "github_ssh_alias": spec.get("github_ssh_alias", ""), "revision": revision, "files": files,
                    "sha256": hashlib.sha256(prompt.encode()).hexdigest()}
