"""Resolve a configured AI's registry row and tracked home documents at driver start."""
import errno
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

from launcher import call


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
    except OSError as error:
        words = call("ai_identity", "home_error", name, home, type(error).__name__,
                     error.errno == errno.EPERM and sys.platform == "darwin")
        raise HomeUnreadable(home, error, words) from None


def committed_home_file(git, revision, filename):
    """Only committed blobs are read. A working-tree file can change after the revision check."""
    blob = f"{revision}:{filename}"
    size = int(output([*git, "cat-file", "-s", blob]).decode().strip())
    call("ai_identity", "check_size", filename, size)
    return output([*git, "cat-file", "blob", blob]).decode("utf-8")


def registry_items(config, *arguments):
    command = call("ai_identity", "registry_command", config, arguments)
    return call("ai_identity", "registry_items", json.loads(output(command)))


def bus_roster(config, include_policy=False):
    return call("ai_identity", "roster", registry_items(config, "list"), include_policy, False)


def bus_grants(config):
    return call("ai_identity", "roster", registry_items(config, "list"), False, True)


def resolve(config, name, harness=None):
    call("ai_identity", "check_name", name)
    items = registry_items(config, "show", name)
    row = call("ai_identity", "select_row", items, name, harness)
    home = row["startup"]["home"]
    readable_home(name, home)
    git = ["git", "-C", home]
    top = output([*git, "rev-parse", "--show-toplevel"]).decode().strip()
    call("ai_identity", "checkout", name, str(Path(home).resolve()), str(Path(top).resolve()))
    revision = output([*git, "rev-parse", "--verify", "HEAD^{commit}"]).decode().strip()
    prefix, named, definition = call("ai_identity", "heading", row, str(Path(home).resolve()))
    pieces = [prefix, named, "nova-config friend: " + json.dumps(definition, ensure_ascii=False)]
    size = sum(len(piece.encode()) + 2 for piece in pieces)
    for filename in row["startup"]["files"]:
        call("ai_identity", "check_file", filename)
        entry = output([*git, "ls-tree", "-z", revision, "--", filename])
        call("ai_identity", "check_entry", name, filename, entry.startswith((b"100644 blob ", b"100755 blob ")))
        contents = committed_home_file(git, revision, filename)
        piece = call("ai_identity", "document", name, filename, contents)
        size += len(piece.encode()) + 2
        call("ai_identity", "check_context", name, size)
        pieces.append(piece)
    prompt = "\n\n".join(pieces)
    return prompt, call("ai_identity", "identity", row, revision, hashlib.sha256(prompt.encode()).hexdigest())
