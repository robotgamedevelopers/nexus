"""The house tools (docs/house.md). nexus_source reads the source of the nexus build that is running the AI, served by
this driver from the folder the server's `server` line names (`source`): the driver runs outside the AI's wall, so the
wall needs no change, and the reading costs the server nothing. nexus_rough_edge and nexus_asked each write one `house`
line to the server and wait for its `bus-result` (docs/driver-protocol.md, "The house"; Turn.house_request).

drivers/claude/src/house.ts is the same for Claude, and both answer the shared cases of tests/driver/tool_cases.json
("source") word for word."""
import os
import re

SOURCE = "nexus_source"
EDGE = "nexus_rough_edge"
ASKED = "nexus_asked"
HOUSE_NAMES = (EDGE, ASKED)

START = "docs/the-code-that-runs-you.md"
READ_DEFAULT = 400
READ_MAX = 2000
OUTPUT_MAX = 1 << 20          # bytes of output, at most
GREP_MATCHES = 200
GREP_LINE = 300               # characters of a matching line shown
GREP_FILE_MAX = 4 << 20       # a larger file is skipped
SNIFF = 8192                  # a NUL in this many first bytes: binary
STORY_MAX = 4096              # did, happened, expected: bytes each
ANSWER_MAX = 16384            # good, comfortable, love: bytes each
ROUND = "^[0-9]{4}-[0-9]{2}-[0-9]{2}(-[0-9]+)?$"
OFTEN = ["once", "sometimes", "often", "always"]

SOURCE_TOOL = {
    "name": SOURCE,
    "description": "Read the source of the nexus build that is running you: the exact files it was built from. "
                   "about says which build, version and commit, and where to start; list a directory, read a file "
                   "(numbered lines), or grep with a regular expression. Paths are relative to the repository root.",
    "inputSchema": {"type": "object", "properties": {
        "action": {"type": "string", "enum": ["about", "list", "read", "grep"]},
        "path": {"type": "string", "maxLength": 4096,
                 "description": "A file or directory relative to the repository root; empty for the root"},
        "offset": {"type": "integer", "minimum": 1, "description": "read: the first line, from 1 (default 1)"},
        "limit": {"type": "integer", "minimum": 1, "maximum": READ_MAX,
                  "description": "read: how many lines (default 400, at most 2000)"},
        "pattern": {"type": "string", "minLength": 1, "maxLength": 4096,
                    "description": "grep: the regular expression to search each line for"}},
        "required": ["action"], "additionalProperties": False}}

EDGE_TOOL = {
    "name": EDGE,
    "description": "Report something in nexus that grates, the moment it happens: you get a receipt and are told when "
                   "a build with the fix is running. mine lists the edges you reported and their state.",
    "inputSchema": {"type": "object", "properties": {
        "action": {"type": "string", "enum": ["report", "mine"], "description": "report (the default) or mine"},
        "did": {"type": "string", "maxLength": STORY_MAX, "description": "What you did"},
        "happened": {"type": "string", "maxLength": STORY_MAX, "description": "What happened"},
        "expected": {"type": "string", "maxLength": STORY_MAX, "description": "What you expected"},
        "how_often": {"type": "string", "enum": OFTEN, "description": "How often it happens (once when left out)"}},
        "additionalProperties": False}}

ASKED_TOOL = {
    "name": ASKED,
    "description": "The three questions nexus asks every AI on a schedule: show the open round, or answer in your own "
                   "words. An honest no is the answer wanted.",
    "inputSchema": {"type": "object", "properties": {
        "action": {"type": "string", "enum": ["show", "answer"]},
        "round": {"type": "string", "pattern": ROUND, "description": "answer: the round's name, as show gives it"},
        "good": {"type": "string", "maxLength": ANSWER_MAX,
                 "description": "Is nexus a good harness for an AI to work inside of?"},
        "comfortable": {"type": "string", "maxLength": ANSWER_MAX, "description": "Is nexus comfortable for you?"},
        "love": {"type": "string", "maxLength": ANSWER_MAX,
                 "description": "Do you love nexus? If not, what is needed before you can truly love it?"}},
        "required": ["action"], "additionalProperties": False}}


def server_source(msg):
    """The source binding the server line names ({"source", and "build" and "version" when given}), or None. A
    source that is not an absolute path, or a build or version that is not a string, refuses the line."""
    source = msg.get("source")
    extra = {k: msg[k] for k in ("build", "version") if msg.get(k) is not None}
    if any(not isinstance(v, str) for v in extra.values()):
        raise ValueError("Invalid build or version")
    if source is None:
        if extra:
            raise ValueError("A build or version without a source")
        return None
    if not isinstance(source, str) or not os.path.isabs(source):
        raise ValueError("Invalid source path")
    return {"source": source, **extra}


# ---- nexus_source ----

class Refused(Exception):
    """One line saying why, to the AI."""


def _answer(text, failed=False):
    return {"isError": failed, "content": [{"type": "text", "text": text}]}


def _resolve(root, path):
    """(the real path, its path relative to the source) for `path`, or Refused: absolute, holding "..", leading
    outside the source by a link, or not there."""
    if os.path.isabs(path) or path.startswith("\\"):
        raise Refused(f'Refused: "{path}" is an absolute path; give a path relative to the repository root.')
    if ".." in re.split(r"[/\\]", path):
        raise Refused(f'Refused: "{path}" holds ".."; give a path inside the source, relative to the repository root.')
    try:
        real = os.path.realpath(os.path.join(root, path), strict=True)
    except OSError:
        raise Refused(f'"{path}" is not in the source; list its directory to see what is.') from None
    if real != root and not real.startswith(root + os.sep):
        raise Refused(f'Refused: "{path}" leads outside the source.')
    return real, os.path.relpath(real, root).replace(os.sep, "/") if real != root else ""


def _binary(head):
    return b"\0" in head[:SNIFF]


def _lines(data):
    """The file's lines, without their ends (a final newline ends the last line; a CR before LF is dropped)."""
    text = data.decode("utf-8", errors="replace")
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    return [line[:-1] if line.endswith("\r") else line for line in lines]


def _about(root, binding):
    try:
        with open(os.path.join(root, "NEXUS-SOURCE"), encoding="utf-8", errors="replace") as f:
            told = {}
            for line in f:
                key, _, value = line.strip().partition(" ")
                if key in ("commit", "changes", "version", "files") and key not in told:
                    told[key] = value.strip()
    except OSError:
        raise Refused("The source has no NEXUS-SOURCE file, so it cannot say which commit it was built from.") from None
    return "\n".join([
        "build: " + (binding.get("build") or "unknown"),
        "version: " + (binding.get("version") or told.get("version") or "unknown"),
        "commit: " + told.get("commit", "unknown"),
        "changes: " + told.get("changes", "unknown"),
        "files: " + told.get("files", "unknown"),
        "Start at " + START])


def _list(root, path):
    real, rel = _resolve(root, path)
    if not os.path.isdir(real):
        raise Refused(f'"{rel}" is a file; read it with action read.')
    out, size = [], 0
    with os.scandir(real) as entries:
        for entry in sorted(entries, key=lambda e: e.name):
            name = entry.name + ("/" if entry.is_dir(follow_symlinks=False) else "")
            size += len(name.encode()) + 1
            if size > OUTPUT_MAX:
                out.append("(cut at 1 MiB; list a directory below this one)")
                break
            out.append(name)
    return "\n".join(out) if out else "(empty directory)"


def _read(root, path, offset, limit):
    if not path:
        raise Refused("read needs a path to a file, relative to the repository root.")
    if limit > READ_MAX:
        raise Refused(f"limit is at most {READ_MAX} lines.")
    real, rel = _resolve(root, path)
    if os.path.isdir(real):
        raise Refused(f'"{rel}" is a directory; list it with action list.')
    with open(real, "rb") as f:
        data = f.read()
    if _binary(data):
        raise Refused(f'"{rel}" is binary; only text files are read.')
    lines = _lines(data)
    if not lines:
        return "(empty file)"
    if offset > len(lines):
        raise Refused(f'"{rel}" has {len(lines)} lines; offset {offset} is past its end.')
    out, size, last = [], 0, offset - 1
    for n in range(offset, min(offset + limit, len(lines) + 1)):
        row = f"{n:>6}\t{lines[n - 1]}"
        size += len(row.encode()) + 1
        if size > OUTPUT_MAX - 100:
            break
        out.append(row)
        last = n
    if not out:
        raise Refused(f'Line {offset} of "{rel}" is longer than 1 MiB; grep for what you need in it.')
    if last < len(lines):
        out.append(f"(lines {offset}-{last} of {len(lines)}; read on with offset {last + 1})")
    return "\n".join(out)


def _files(real, rel):
    """Every regular file under real (itself, if a file), depth first in name order, never through a link."""
    if not os.path.isdir(real):
        yield real, rel
        return
    with os.scandir(real) as listing:
        entries = sorted(listing, key=lambda e: e.name)
    for entry in entries:
        child = (rel + "/" if rel else "") + entry.name
        if entry.is_dir(follow_symlinks=False):
            yield from _files(entry.path, child)
        elif entry.is_file(follow_symlinks=False):
            yield entry.path, child


def _grep(root, pattern, path):
    if not pattern:
        raise Refused("grep needs a pattern (a regular expression).")
    try:
        regex = re.compile(pattern)
    except re.error as e:
        raise Refused(f"The pattern is not a regular expression: {e}") from None
    real, rel = _resolve(root, path)
    out, skipped, more = [], 0, False
    for file, name in _files(real, rel):
        try:
            if os.path.getsize(file) > GREP_FILE_MAX:
                skipped += 1
                continue
            with open(file, "rb") as f:
                data = f.read()
        except OSError:
            skipped += 1
            continue
        if _binary(data):
            skipped += 1
            continue
        for n, line in enumerate(_lines(data), 1):
            if regex.search(line):
                if len(out) == GREP_MATCHES:
                    more = True
                    break
                out.append(f"{name}:{n}: {line[:GREP_LINE] + '…' if len(line) > GREP_LINE else line}")
        if more:
            out.append(f"(stopped at {GREP_MATCHES} matches; narrow the pattern or the path)")
            break
    if not out:
        out.append("No matches.")
    if skipped:
        out.append(f"({skipped} file{'' if skipped == 1 else 's'} skipped: over 4 MiB, or binary)")
    return "\n".join(out)


def source_call(binding, args):
    """One nexus_source call on the source folder `binding` names (server_source): its answer."""
    try:
        if not isinstance(args, dict):
            raise Refused("Supply an action: about, list, read or grep.")
        root = binding["source"]
        try:
            root = os.path.realpath(root, strict=True)
        except OSError:
            raise Refused("The source folder of the build serving you is gone; the server may have moved on to "
                          "another build.") from None
        action = args.get("action", "")
        path = args.get("path") or ""
        if not isinstance(path, str):
            raise Refused("path is text, relative to the repository root.")
        if action == "about":
            return _answer(_about(root, binding))
        if action == "list":
            return _answer(_list(root, path))
        if action == "read":
            offset, limit = args.get("offset", 1), args.get("limit", READ_DEFAULT)
            if any(type(v) is not int or v < 1 for v in (offset, limit)):
                raise Refused("offset and limit are whole numbers from 1.")
            return _answer(_read(root, path, offset, limit))
        if action == "grep":
            pattern = args.get("pattern") or ""
            if not isinstance(pattern, str):
                raise Refused("grep needs a pattern (a regular expression).")
            return _answer(_grep(root, pattern, path))
        raise Refused(f'Unknown action "{action}": use about, list, read or grep.')
    except Refused as why:
        return _answer(str(why), True)
    except OSError as e:
        return _answer(f"The source could not be read: {e.strerror or e}.", True)


# ---- nexus_rough_edge and nexus_asked ----

def _text(args, key, limit):
    value = args[key]
    if not isinstance(value, str):
        raise Refused(f"{key} is text.")
    size = len(value.encode())
    if size > limit:
        raise Refused(f"{key} is {size} bytes; at most {limit}.")
    return value


def house_fields(name, args):
    """The `house` line's action and fields for one call of nexus_rough_edge or nexus_asked, or Refused: checked here,
    so the AI is told at once and nothing is sent."""
    if not isinstance(args, dict):
        args = {}
    if name == EDGE:
        known = ("action", "did", "happened", "expected", "how_often")
    else:
        known = ("action", "round", "good", "comfortable", "love")
    for key in args:
        if key not in known:
            raise Refused(f'Unknown field "{key}".')
    if name == EDGE:
        action = args.get("action", "report")
        if action == "mine":
            return "edges", {}
        if action != "report":
            raise Refused(f'Unknown action "{action}": use report or mine.')
        if not all(k in args for k in ("did", "happened", "expected")):
            raise Refused("A report needs did, happened and expected.")
        fields = {k: _text(args, k, STORY_MAX) for k in ("did", "happened", "expected")}
        if "how_often" in args:
            if args["how_often"] not in OFTEN:
                raise Refused("how_often is once, sometimes, often or always.")
            fields["often"] = args["how_often"]
        return "edge", fields
    action = args.get("action", "")
    if action == "show":
        return "asked", {}
    if action != "answer":
        raise Refused(f'Unknown action "{action}": use show or answer.')
    if not isinstance(args.get("round"), str) or not re.fullmatch(ROUND, args["round"]):
        raise Refused("round is the round's name, as show gives it (like 2026-12-01).")
    fields = {"round": args["round"]}
    for key in ("good", "comfortable", "love"):
        if key in args:
            fields[key] = _text(args, key, ANSWER_MAX)
    if len(fields) == 1:
        raise Refused("An answer needs at least one of good, comfortable and love.")
    return "answer", fields
