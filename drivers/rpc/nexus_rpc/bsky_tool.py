"""Minimal server-brokered Bluesky tool (nexus_bsky, roadmap t-v1-bsky-min).

The AI passes only action and action-specific parameters; never a credential, account, or AI selector.
Every call is validated here first and relayed to nexus-server as one `bsky` protocol line."""
import re

from . import served

BSKY = "nexus_bsky"
BSKY_TOOL = served.tool(BSKY)

ACTIONS = ("timeline", "notifications", "post", "reply", "follow")
FORBIDDEN_CREDENTIAL_KEYS = frozenset({"ai", "account", "credential", "secret", "handle", "password", "as", "from"})
CROSS_AI_REFUSAL = (
    "Refused: nexus_bsky uses only this AI's own server-held Bluesky credential; "
    "naming another AI or credential is not allowed."
)

MAX_TEXT_BYTES = 3000
MAX_TEXT_GRAPHEMES = 300
_BSKY_REF = re.compile(r"(?<![A-Za-z0-9_])BSKY_[A-Za-z0-9_]+")
_URI = re.compile(r"^at://[^\s]+$")
_CID = re.compile(r"^[A-Za-z0-9._:-]+$")
_HANDLE = re.compile(r"^[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)+$")
_DID = re.compile(r"^did:[a-z0-9]+:[A-Za-z0-9._:%-]+$")


class Refused(Exception):
    """One line saying why, to the AI."""


def grapheme_count(text):
    """Approximate Bluesky grapheme count (UTF-8 codepoints minus combining marks, modifiers, and ZWJ sequences)."""
    count = 0
    after_zwj = False
    for ch in text:
        cp = ord(ch)
        if cp == 0x200D:
            after_zwj = True
            continue
        if (0x0300 <= cp <= 0x036F or 0x1AB0 <= cp <= 0x1AFF or 0x1DC0 <= cp <= 0x1DFF or
                0x20D0 <= cp <= 0x20FF or 0xFE00 <= cp <= 0xFE0F or 0xFE20 <= cp <= 0xFE2F or
                0xE0100 <= cp <= 0xE01EF or 0x1F3FB <= cp <= 0x1F3FF):
            continue
        if after_zwj:
            after_zwj = False
            continue
        count += 1
    return count


def _check_text(args):
    text = args.get("text")
    if not isinstance(text, str) or not text:
        raise Refused("text is required and must be a non-empty string.")
    if "\0" in text:
        raise Refused("text cannot contain NUL bytes.")
    if len(text.encode("utf-8")) > MAX_TEXT_BYTES:
        raise Refused("text exceeds 3000 bytes.")
    if grapheme_count(text) > MAX_TEXT_GRAPHEMES:
        raise Refused("text exceeds 300 graphemes.")
    return text


def bsky_fields(args):
    """Validate nexus_bsky arguments and return protocol fields for a `bsky` line, or raise Refused."""
    if not isinstance(args, dict):
        raise Refused("nexus_bsky arguments must be an object.")
    known = {"action", "text", "uri", "cid", "actor", "limit"}
    for key in args:
        if key in FORBIDDEN_CREDENTIAL_KEYS:
            raise Refused(CROSS_AI_REFUSAL)
        if key not in known:
            raise Refused(f'Unknown field "{key}".')
    for key in ("uri", "cid", "actor"):
        val = args.get(key)
        if isinstance(val, str) and _BSKY_REF.search(val):
            raise Refused(CROSS_AI_REFUSAL)
    action = args.get("action")
    if not isinstance(action, str) or action not in ACTIONS:
        shown = action if isinstance(action, str) else ""
        raise Refused(f'Unknown action "{shown}": use timeline, notifications, post, reply, or follow.')
    if action in ("timeline", "notifications"):
        for extra in ("text", "uri", "cid", "actor"):
            if extra in args and args[extra] is not None:
                raise Refused(f"{action} takes only action and optional limit (1..50).")
        out = {"action": action}
        if "limit" in args and args["limit"] is not None:
            limit = args["limit"]
            if type(limit) is not int or limit < 1 or limit > 50:
                raise Refused("limit must be an integer from 1 to 50.")
            out["limit"] = limit
        return out
    if action == "post":
        for extra in ("uri", "cid", "actor", "limit"):
            if extra in args and args[extra] is not None:
                raise Refused("post takes only action and text.")
        return {"action": "post", "text": _check_text(args)}
    if action == "reply":
        for extra in ("actor", "limit"):
            if extra in args and args[extra] is not None:
                raise Refused("reply takes only action, text, uri, and optional cid.")
        text = _check_text(args)
        uri = args.get("uri")
        if not isinstance(uri, str) or len(uri) > 512 or not _URI.fullmatch(uri):
            raise Refused("reply requires uri starting with at://.")
        out = {"action": "reply", "text": text, "uri": uri}
        if "cid" in args and args["cid"] is not None:
            cid = args["cid"]
            if not isinstance(cid, str) or not cid or len(cid) > 256 or not _CID.fullmatch(cid):
                raise Refused("cid must be a valid CID string.")
            out["cid"] = cid
        return out
    for extra in ("text", "uri", "cid", "limit"):
        if extra in args and args[extra] is not None:
            raise Refused("follow takes only action and actor.")
    actor = args.get("actor")
    if not isinstance(actor, str):
        raise Refused("follow requires actor (a Bluesky handle or did:...).")
    clean = actor[1:] if actor.startswith("@") else actor
    if len(clean) < 3 or len(clean) > 253 or not (_HANDLE.fullmatch(clean) or _DID.fullmatch(clean)):
        raise Refused("follow requires actor (a Bluesky handle or did:...).")
    return {"action": "follow", "actor": actor}
