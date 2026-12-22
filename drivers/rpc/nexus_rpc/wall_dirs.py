"""An AI's configured directories (ais.json writable_dirs and readable_dirs, the driver's --write-dir and --read-dir),
as every RPC harness's wall takes them (project_tools.extra_dirs, codex_account.permission_settings): the launcher
checked them (policy/ai_identity.py directory_refusal) and the driver checks them again here, before it grants one,
on the same rules: its own real path (on macOS in the case it has on disk), off the floor (wall_floor.py, from
policy/wall_floor.txt), and strictly inside no directory an AI writes (NEXUS_AI_WRITERS, the one list the server and
the launcher hand on)."""
import os
from pathlib import Path
import stat
import sys

from .wall_floor import FLOOR

WRITERS_VARIABLE = "NEXUS_AI_WRITERS"


def fold(path):
    """On macOS, whose file systems ignore case by default, a path in one case: a fold only ever refuses more."""
    return str(path).lower() if sys.platform == "darwin" else str(path)


def under(path, root):
    path, root = fold(path), fold(root)
    return path == root or root == "/" or path.startswith(root.rstrip("/") + "/")


def real_path(path):
    """Every link resolved and, on macOS, each component in its case on disk (F_GETPATH), which os.path.realpath does
    not give."""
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


# A directory the wall grants an AI to write (its own directory, its memory directory, its temporary directory, a
# configured write directory, the project shell's workspace) is granted by its name at every start, and whoever writes
# inside a directory could once move it away and leave a link at its name. So one is granted only while it is the
# directory itself: no link at its name or in its path (its own real path), a directory, owned by the person nexus runs
# as. One that is not is never resolved and granted as what it names: the start is refused, with the directory and the
# reason (root_refusal). The server and the Claude driver check the same (src/policy/host.h grantRootRefusal,
# drivers/claude/src/grant-root.ts).
#
# Codex builds its own sandbox profile from the directories this driver hands it, and nexus cannot add a rule to it
# that keeps a directory at its name while the AI runs: this check at each start is the guard for Codex's wall.
# nova-sandbox's own profile, the project shell's wall, has such a rule (tools/sandbox/profile.go heldNames).
ROOT_RULE = ("the wall grants a directory only as itself, owned by the person nexus runs as, and never what a link "
             "names")
# macOS's own links at the root, which only the system writes: a path through one is its real path under /private.
DARWIN_ALIASES = ("/tmp", "/var", "/etc")


def is_own_real_path(named, real, platform=None):
    """Whether the path `named` is its own real path when the file system resolves it to `real`: the same, or on macOS
    the same but for the system's own links at the root (/tmp, /var and /etc, each in /private) and the case of its
    letters, which name the same directory there."""
    named, real = str(named), str(real)
    if real == named:
        return True
    if (sys.platform if platform is None else platform) != "darwin":
        return False
    aliased = "/private" + named if any(named == a or named.startswith(a + "/") for a in DARWIN_ALIASES) else named
    return real.lower() in (named.lower(), aliased.lower())


def case_link_in(named, real):
    """Where `named` resolves to `real` only by macOS's aliases and the case of its letters (is_own_real_path), the
    first component of the name that is a symbolic link (or is not there), or None. Every component is looked at, not
    only those whose case differs: on a volume that tells case apart (case-sensitive APFS) a link in a component of the
    same case can lead into a directory spelled in another case (p/q a link to P/q), which the case-blind compare alone
    would take for the name. A name with no link in it is the directory itself, in whatever case the volume holds it."""
    named, real = str(named), str(real)
    aliased = named
    if real.startswith("/private/") and any(named == a or named.startswith(a + "/") for a in DARWIN_ALIASES):
        aliased = "/private" + named
    a, b = aliased.split("/"), real.split("/")
    if len(a) != len(b):
        return aliased
    for i in range(1, len(a)):
        prefix = "/".join(a[:i + 1])
        try:
            if stat.S_ISLNK(os.lstat(prefix).st_mode):
                return prefix
        except OSError:
            return prefix
    return None


def grant_root(item, uid=None, platform=None):
    """`item` as the wall may grant it to write: (real, ""), its real path, resolved once here (the name itself, but for
    macOS's own aliases and the case of its letters), or (None, why): it is not there, is a symbolic link, is not its
    own real path, is not a directory, or belongs to a user other than `uid` (the one this runs as). What stands at the
    name is looked at first, no link followed. A caller grants `real` and never resolves the name again: a second
    resolution could find another directory there (a name changed between the check and the grant)."""
    if not isinstance(item, (str, os.PathLike)) or not os.path.isabs(item):
        return None, "is not an absolute path"
    named = os.path.normpath(os.fspath(item))
    try:
        at = os.lstat(named)
    except OSError:
        return None, "is not there"
    if stat.S_ISLNK(at.st_mode):
        real = os.path.realpath(named)
        return None, f"is a symbolic link (to {real if os.path.exists(real) else 'nothing that is there'})"
    real = real_path(named)
    if not is_own_real_path(named, real, platform) or (real != named and case_link_in(named, real)):
        return None, f"is not its own real path (it is {real}: a link stands in its path)"
    if not stat.S_ISDIR(at.st_mode):
        return None, "is not a directory"
    if at.st_uid != (os.getuid() if uid is None else uid):
        return None, f"belongs to another user (uid {at.st_uid}), not the person nexus runs as"
    return real, ""


def root_refusal(item, uid=None, platform=None):
    """Why the directory `item` is not granted to write as itself, or "" (grant_root)."""
    return grant_root(item, uid, platform)[1]


def on_floor(path, home):
    """Whether `path` (as found: resolved) is, holds or is inside an entry of the floor under `home` (as given and as it
    resolves), compared as fold compares on this system: a path no wall reaches, whatever named it."""
    for h in {os.path.normpath(str(home)), os.path.realpath(str(home))}:
        for store in FLOOR:
            if under(path, h + "/" + store) or under(h + "/" + store, path):
                return True
    return False


def writers(environ=None):
    """The directories an AI writes, as the launcher handed them on (empty when it handed none: a driver run by hand)."""
    value = (os.environ if environ is None else environ).get(WRITERS_VARIABLE, "")
    return [p for p in value.split(":") if os.path.isabs(p) and p != "/"]


def refusal(item, home=None, environ=None):
    """Why the configured directory `item` is not granted, or ""."""
    if not isinstance(item, str) or not os.path.isabs(item) or not Path(item).is_dir():
        return "is not an existing absolute directory"
    real = real_path(item)
    if real != os.path.normpath(item):
        return f"is not its own real path (it is {real}); name the directory itself in ais.json"
    home = str(Path.home()) if home is None else home
    for h in {os.path.normpath(home), os.path.realpath(home)}:
        if under(h, real):
            return "is the home directory or holds it"
        for store in FLOOR:
            if under(real, h + "/" + store) or under(h + "/" + store, real):
                return f"is, holds or is inside ~/{store}, which no AI's wall reaches"
    for w in writers(environ):
        for form in {os.path.normpath(w), os.path.realpath(w)}:
            if fold(form) != fold(real) and under(real, form):
                return f"is inside {form}, a directory an AI writes, which could put a link in its place"
    return ""
