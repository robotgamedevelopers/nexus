"""The house tools (docs/house.md). nexus_source reads the source of the nexus build that is running the AI, served by
this driver from the folder the server's `server` line names (`source`): the driver runs outside the AI's wall, so the
wall needs no change, and the reading costs the server nothing. nexus_rough_edge and nexus_asked each write one `house`
line to the server and wait for its `bus-result` (docs/driver-protocol.md, "The house"; Turn.house_request).

drivers/claude/src/house.ts is the same for Claude, and both answer the shared cases of tests/driver/tool_cases.json
("source") word for word."""
import os
import re

from . import served

SOURCE = "nexus_source"
EDGE = "nexus_rough_edge"
ASKED = "nexus_asked"
HOUSE_NAMES = (EDGE, ASKED)
UI = "nexus_ui"
VERSION = "nexus_version"
DISCORD = "nexus_discord"
UI_VERBS = ("show", "set", "unset", "undo", "history", "check", "apply", "promote")
UI_KEY_MAX = 256              # a setting's dotted key, bytes
UI_VALUE_MAX = 16384          # a setting's value, bytes
UI_WHO_MAX = 256              # who asked, bytes
DISCORD_ACTIONS = ("guilds", "channels", "read", "send", "reply", "react")
DISCORD_FORBIDDEN = ("ai", "account", "credential", "credentials", "secret", "token", "bot", "bot_token", "discord", "as", "from")
DISCORD_CROSS_AI_REFUSAL = ("Refused: nexus_discord uses only this AI's own server-held Discord bot credential; "
                            "naming another AI or credential is not allowed.")
DISCORD_TEXT_MAX = 2000       # characters (code points), per Discord API
DISCORD_EMOJI_BYTES = 128
DISCORD_LIMIT_MAX = 50
DISCORD_SNOWFLAKE = re.compile(r"^[0-9]{1,22}$")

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

# Each tool's description and schema are tools.json's (served.py), as for every nexus tool.
SOURCE_TOOL = served.tool(SOURCE)
EDGE_TOOL = served.tool(EDGE)
ASKED_TOOL = served.tool(ASKED)
UI_TOOL = served.tool(UI)
VERSION_TOOL = served.tool(VERSION)
DISCORD_TOOL = served.tool(DISCORD)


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
    if name == UI:
        return ui_fields(args)
    if name == DISCORD:
        return discord_fields(args)
    if name == VERSION:
        for key in args:
            raise Refused(f'Unknown field "{key}".')
        return "version", {}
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


# ---- nexus_ui ----

def ui_fields(args):
    """The `house` line's fields for one nexus_ui call (action "ui"), or Refused: the shape checked here, the setting
    itself by the window's own validator (docs/ui-configuration.md)."""
    for key in args:
        if key not in ("action", "key", "value", "who"):
            raise Refused(f'Unknown field "{key}".')
    verb = args.get("action")
    if verb not in UI_VERBS:
        raise Refused(f'Unknown action "{verb if isinstance(verb, str) else ""}": use show, set, unset, undo, history, check, apply or promote.')
    fields = {"verb": verb}
    limits = {"key": UI_KEY_MAX, "value": UI_VALUE_MAX, "who": UI_WHO_MAX}
    for key in ("key", "value", "who"):
        if key in args:
            fields[key] = _text(args, key, limits[key])
    if verb == "promote":
        if "key" in args or "value" in args:
            raise Refused("promote takes no key or value.")
        if not fields.get("who", "").strip():
            raise Refused("promote needs who asked for the change.")
    if verb in ("check", "apply"):
        if "key" in args:
            raise Refused(f"{verb} takes no key.")
        if not fields.get("value", "").strip():
            raise Refused(f"{verb} needs the client config as JSON text in value.")
        if verb == "apply" and not fields.get("who", "").strip():
            raise Refused("apply needs who asked for the change.")
    return "ui", fields


# ---- nexus_discord ----

def _snowflake(args, key, verb):
    val = args.get(key)
    if isinstance(val, str) and "DISCORD_" in val:
        raise Refused(DISCORD_CROSS_AI_REFUSAL)
    if not isinstance(val, str) or not DISCORD_SNOWFLAKE.fullmatch(val):
        raise Refused(f"{verb} requires {key} as a Discord snowflake (1 to 22 digits).")
    return val


def _discord_text(args):
    val = args.get("text")
    if not isinstance(val, str) or not (1 <= len(val) <= DISCORD_TEXT_MAX):
        raise Refused("text must be valid UTF-8, 1 to 2000 characters.")
    try:
        val.encode("utf-8", errors="strict")
    except UnicodeEncodeError:
        raise Refused("text must be valid UTF-8, 1 to 2000 characters.") from None
    return val


def _discord_emoji(args):
    val = args.get("emoji")
    if not isinstance(val, str) or not val:
        raise Refused("emoji must be valid UTF-8, 1 to 128 bytes, without whitespace or path separators.")
    try:
        raw = val.encode("utf-8", errors="strict")
    except UnicodeEncodeError:
        raise Refused("emoji must be valid UTF-8, 1 to 128 bytes, without whitespace or path separators.") from None
    if len(raw) > DISCORD_EMOJI_BYTES or ".." in val or any(
            ord(c) <= 0x20 or ord(c) == 0x7F or c in "/?#\\" for c in val):
        raise Refused("emoji must be valid UTF-8, 1 to 128 bytes, without whitespace or path separators.")
    return val


def discord_fields(args):
    """The `house` line's fields for one nexus_discord call (action "discord"), or Refused before anything is sent."""
    if not isinstance(args, dict):
        args = {}
    for key in args:
        if key in DISCORD_FORBIDDEN:
            raise Refused(DISCORD_CROSS_AI_REFUSAL)
    known = ("action", "guild_id", "channel_id", "message_id", "text", "emoji", "limit")
    for key in args:
        if key not in known:
            raise Refused(f'Unknown field "{key}".')
    for key in ("guild_id", "channel_id", "message_id"):
        val = args.get(key)
        if isinstance(val, str) and "DISCORD_" in val:
            raise Refused(DISCORD_CROSS_AI_REFUSAL)
    verb = args.get("action")
    if not isinstance(verb, str) or verb not in DISCORD_ACTIONS:
        shown = verb if isinstance(verb, str) else ""
        raise Refused(f'Unknown action "{shown}": use guilds, channels, read, send, reply or react.')
    fields = {"verb": verb}
    if verb == "guilds":
        if len(args) > 1:
            raise Refused("guilds takes only action.")
        return "discord", fields
    if verb == "channels":
        extra = [k for k in args if k not in ("action", "guild_id")]
        if extra:
            raise Refused("channels takes only action and guild_id.")
        fields["guild_id"] = _snowflake(args, "guild_id", verb)
        return "discord", fields
    fields["channel_id"] = _snowflake(args, "channel_id", verb)
    if verb == "read":
        extra = [k for k in args if k not in ("action", "channel_id", "limit")]
        if extra:
            raise Refused("read takes only action, channel_id, and optional limit.")
        if "limit" in args:
            lim = args["limit"]
            if type(lim) is not int or lim < 1 or lim > DISCORD_LIMIT_MAX:
                raise Refused("limit must be 1 to 50.")
            fields["limit"] = lim
        return "discord", fields
    if verb == "send":
        extra = [k for k in args if k not in ("action", "channel_id", "text")]
        if extra:
            raise Refused("send takes only action, channel_id, and text.")
        fields["text"] = _discord_text(args)
        return "discord", fields
    fields["message_id"] = _snowflake(args, "message_id", verb)
    if verb == "reply":
        extra = [k for k in args if k not in ("action", "channel_id", "message_id", "text")]
        if extra:
            raise Refused("reply takes only action, channel_id, message_id, and text.")
        fields["text"] = _discord_text(args)
        return "discord", fields
    extra = [k for k in args if k not in ("action", "channel_id", "message_id", "emoji")]
    if extra:
        raise Refused("react takes only action, channel_id, message_id, and emoji.")
    fields["emoji"] = _discord_emoji(args)
    return "discord", fields
