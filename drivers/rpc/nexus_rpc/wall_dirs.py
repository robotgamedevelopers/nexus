"""An AI's configured directories (ais.json writable_dirs and readable_dirs, the driver's --write-dir and --read-dir),
as every RPC harness's wall takes them (project_tools.extra_dirs, codex_account.permission_settings): the launcher
checked them (policy/ai_identity.py directory_refusal) and the driver checks them again here, before it grants one,
on the same rules: its own real path (on macOS in the case it has on disk), off the floor (wall_floor.py, from
policy/wall_floor.txt), and strictly inside no directory an AI writes (NEXUS_AI_WRITERS, the one list the server and
the launcher hand on; with none, nothing is granted)."""
import json
import os
from pathlib import Path
import sys
import unicodedata

from .wall_floor import FLOOR

WRITERS_VARIABLE = "NEXUS_AI_WRITERS"
# The part of it that is not this AI's own (another AI's directory, home or writable_dirs; the temporary directories but
# its own): the launcher hands it on beside, and a directory written is none of these and holds none.
OTHERS_VARIABLE = "NEXUS_AI_OTHER_WRITERS"
# What the driver's own drivers-file line gives it to write (the server's NEXUS_AI_OWN_WRITERS), among the others.
OWN_VARIABLE = "NEXUS_AI_OWN_WRITERS"


def fold(path):
    """A path as compared: in Unicode's NFC, and on macOS, whose file systems ignore case by default, in one case. A
    fold only ever refuses more."""
    path = unicodedata.normalize("NFC", str(path))
    return path.lower() if sys.platform == "darwin" else path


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


def writers(environ=None, variable=WRITERS_VARIABLE, empty_ok=False):
    """The directories an AI writes, as the launcher handed them on (`variable`, a JSON array of paths), or None when it
    handed none, an empty list (unless `empty_ok`) or one that is not a JSON array of strings: then no configured
    directory is granted (fail closed)."""
    value = (os.environ if environ is None else environ).get(variable)
    try:
        items = json.loads(value) if value else None
    except ValueError:
        items = None
    if not isinstance(items, list) or (not items and not empty_ok) or not all(isinstance(p, str) for p in items):
        return None
    return [p for p in items if os.path.isabs(p) and p != "/"]


def refusal(item, home=None, environ=None, for_write=False):
    """Why the configured directory `item` is not granted, or "" (checked_dir)."""
    return checked_dir(item, home, environ, for_write)[1]


def _forms(w):
    """A writer as given, as it resolves and in its case on disk: each compared."""
    return {os.path.normpath(w), os.path.realpath(w), real_path(w)}


def checked_dir(item, home=None, environ=None, for_write=False):
    """The configured directory `item` resolved once, and why it is not granted ("" when it is): the path checked is the
    path to grant, so no second resolution after a link was swapped in is what is granted. A directory written
    (`for_write`) is besides none of the directories another AI writes (OTHERS_VARIABLE), nor holds one."""
    reason = _refusal(item, home, environ, for_write)
    return (None, reason) if reason else (Path(os.path.normpath(item)), "")


def _refusal(item, home, environ, for_write):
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
    listed = writers(environ)
    if listed is None:
        return (f"is not granted: no list of the directories AIs write was handed on ({WRITERS_VARIABLE}), so none "
                "can be checked")
    for w in listed:
        for form in _forms(w):
            if fold(form) != fold(real) and under(real, form):
                return f"is inside {form}, a directory an AI writes, which could put a link in its place"
    if for_write:
        others = writers(environ, OTHERS_VARIABLE, empty_ok=True)
        if others is None:
            return (f"is not granted to write: no list of the directories other AIs write was handed on "
                    f"({OTHERS_VARIABLE}), so none can be checked")
        # Its own drivers-file line's directories (NEXUS_AI_OWN_WRITERS, from the server) it may be, never hold.
        # The very same path, never one that only folds to it: on Linux two names differing in Unicode normalization or
        # case are two directories. Folding is for refusing only.
        own_line = {f for w in (writers(environ, OWN_VARIABLE, empty_ok=True) or []) for f in _forms(w)}
        for w in others:
            for form in _forms(w):
                if under(form, real) and not (form == real and form in own_line):
                    return (f"{'is' if fold(form) == fold(real) else 'holds'} {form}, a directory another AI writes, "
                            "which this AI could then rename and put a link in its place")
    return ""
