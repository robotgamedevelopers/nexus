"""Open a named secondary session for the calling AI (nexus_session_open)."""
from . import served

NAME = "nexus_session_open"
TOOL = served.tool(NAME)
MAX_NAME_BYTES = 64
MAX_BRIEF_BYTES = 32000


class Refused(Exception):
    pass


def normalize_name(value):
    if not isinstance(value, str):
        raise Refused("Supply a string session name.")
    try:
        value.encode("utf-8")
    except UnicodeEncodeError as exc:
        raise Refused("Session name must be valid UTF-8.") from exc
    clean = value.strip().lower()
    if not clean:
        raise Refused("Session name cannot be empty.")
    if len(clean.encode("utf-8")) > MAX_NAME_BYTES:
        raise Refused(f"Session name must be at most {MAX_NAME_BYTES} UTF-8 bytes.")
    for ch in clean:
        cp = ord(ch)
        if (cp < 0x20 or 0x7f <= cp <= 0x9f or cp in (0x061c, 0x200e, 0x200f) or 0x202a <= cp <= 0x202e
                or 0x2066 <= cp <= 0x2069 or 0x200b <= cp <= 0x200d or cp in (0x2060, 0xfeff, 0x2028, 0x2029)):
            raise Refused("Session name cannot hold control, bidirectional, zero-width, or separator characters.")
    return clean


def session_open_fields(arguments):
    if not isinstance(arguments, dict):
        raise Refused("nexus_session_open arguments must be an object.")
    unknown = sorted(set(arguments) - {"name", "brief", "toolSummary"})
    if unknown:
        raise Refused(f"Unknown field {unknown[0]!r}.")
    name = normalize_name(arguments.get("name"))
    raw_brief = arguments.get("brief")
    if not isinstance(raw_brief, str):
        raise Refused("Supply a string brief.")
    try:
        raw_brief.encode("utf-8")
    except UnicodeEncodeError as exc:
        raise Refused("Brief must be valid UTF-8.") from exc
    brief = raw_brief.strip()
    if not brief or "\x00" in brief:
        raise Refused("Brief must be non-empty text without NUL bytes.")
    if len(brief.encode("utf-8")) > MAX_BRIEF_BYTES:
        raise Refused(f"Brief must be at most {MAX_BRIEF_BYTES} UTF-8 bytes.")
    summary = arguments.get("toolSummary")
    if summary is not None and not isinstance(summary, str):
        raise Refused("toolSummary must be a string.")
    return {"name": name, "brief": brief}
