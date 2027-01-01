"""Vendor session protocols. Each invocation owns one provider process and one nexus turn."""

import asyncio
import base64
import json
from datetime import datetime
import os
import re
import secrets
import stat
import sys
import time
import uuid
import logging

from . import antigravity_account, secret_tool
from .account_runtime import acp_session_params, mcp_spec
from .catalog import (CATALOG_FORMAT, account_lock, account_path, acp_models, acp_option, acp_values, catalog_root,
                      current_catalog, generation, listed_catalog, read_cache, session_catalog, write_json)
from .codex_goal import CodexGoal, goal_request
from .codex_images import CodexTurnImages
from . import image_fit
from .codex_account import PERSONAL_PAID_PLANS
from . import spawn_slots
from .spawn_slots import SpawnSlots
from pathlib import Path


MAX_PENDING_EVENTS = 4096

# The Claude build copies this same file next to wake.js. Keep display summaries separate from the
# full Codex result envelope: the latter is what the model receives.
WAKE = json.loads(Path(__file__).with_name("wake.json").read_text(encoding="utf-8"))


class Failure(Exception):
    def __init__(self, message, code="harness", *, revoked=False, resets_at=None, fix=None, turn_only=False):
        super().__init__(message)
        self.code = code
        self.fix = fix
        self.revoked = revoked
        self.resets_at = resets_at  # a usage limit's reset, Unix seconds, when the provider's failure said it
        # The harness ended this one turn badly and is itself still up (Codex's turn/completed with a status other than
        # completed: a provider's refusal of the turn, such as OpenAI's cyber_policy). The driver ends the turn with
        # the error and keeps the host, with the sub-agents and background programs it runs, as a turn that ends well
        # keeps it (driver.Turn.run's keep; models/RpcWake.tla TurnRefused). Stella, 2026-12-18: each refused turn
        # reaped her Codex app server and ~60 workers with it.
        self.turn_only = turn_only


def usage_limit(resets_at=None):
    return Failure("The provider reports that this account has exhausted its included usage.", "usage-limit",
                   resets_at=resets_at)


def _ms_reset(value):
    """A reset time a harness gives in epoch milliseconds (Muse's resetsAtMs), as Unix seconds; None for anything else."""
    if type(value) is int and 0 < value <= 2**53 * 1000:
        return value // 1000
    return None


def now():
    """The time now, Unix seconds: the one clock a reset time said as a wait ("Resets in 1h29m53s") is read against.
    A test sets it (test_driver.run_fixture, NEXUS_TEST_NOW); nothing else reads the wall clock for a reset."""
    return time.time()


# The longest wait a harness's "resets in" can name: a subscription's windows are hours to a month. A wait further off
# is a misreading, never a time to show.
LATEST_RESET_SECONDS = 32 * 24 * 3600
_UNITS = {"d": 86400, "h": 3600, "m": 60, "s": 1}


def reset_in(said, at):
    """The reset time a harness's words give as a wait from now ("Resets in 1h29m53s", Antigravity's quota notice),
    Unix seconds, with `at` the time now (Unix seconds); None when the words give none that can be read with certainty."""
    if not isinstance(said, str) or type(at) not in (int, float):
        return None
    m = re.search(r"\bresets?\s+in\s+((?:\d{1,5}\s*[dhms]\s*){1,4})(?![a-z])", said, re.I)
    if m is None:
        return None
    seconds = sum(int(n) * _UNITS[u.lower()] for n, u in re.findall(r"(\d+)\s*([dhms])", m.group(1), re.I))
    return int(at + seconds) if 0 < seconds <= LATEST_RESET_SECONDS else None


def quota_reset(provider, error, at=None):
    """When an exhausted quota resets, as the provider's own turn failure says it, Unix seconds; None when it does not.
    Muse's TurnError (and an RPC error's data) carries QuotaDetail {limitKind, resetsAtMs} (the strings of Muse's MSP
    schema in the deployed binary: TurnError kind, message, retryable, quota; QuotaDetail limitKind, resetsAtMs).
    Antigravity's message names a wait ("Resets in 1h29m53s"), read against `at` (the time now, else now()).
    Codex and Grok give no reset time in a failure: theirs comes from the usage the driver reads."""
    if provider == "antigravity" and isinstance(error, dict):
        data = error.get("data", error)
        fields = data if isinstance(data, dict) else {}
        for said in (error.get("message"), fields.get("message"), data):
            found = reset_in(said, now() if at is None else at)
            if found is not None:
                return found
        return None
    if provider != "muse" or not isinstance(error, dict):
        return None
    data = error.get("data", error)
    quota = data.get("quota") if isinstance(data, dict) else None
    return _ms_reset(quota.get("resetsAtMs")) if isinstance(quota, dict) else None


def grok_quota_kind(fields):
    kind = fields.get("errorKind") or fields.get("kind") or fields.get("code")
    return kind in ("usage_limit_reached", "usage_pool_exhausted") if isinstance(kind, str) else None


def rate_limit(provider):
    return Failure(f"The {provider} provider reported a rate limit or overload.", "rate-limit")


def grok_completion_limit(fields):
    # A prompt can be refused in the completion notice or the result's _meta after session/prompt succeeded.
    if grok_quota_kind(fields):
        raise usage_limit()
    if turn_throttle("grok", fields):
        raise rate_limit("grok")


# These are HTTP statuses. A JSON-RPC refusal normally has a negative code and a provider-specific detail.
THROTTLE_STATUSES = (429, 503, 529)


def antigravity_throttle(error, data, fields):
    # ACP may give only the text of the gateway refusal. ResourceExhausted is also
    # used when a particular model has run out of quota. Account limits are
    # classified first by turn_quota; leave per-model refusals on their own path.
    words = " ".join(s for s in (error.get("message"), fields.get("message"), fields.get("reason"),
                                fields.get("status"), data) if isinstance(s, str))
    if re.search(r"\b(?:QUOTA_EXHAUSTED|GEMINI_ENTERPRISE_USER_QUOTA_EXHAUSTED|STOP_REASON_QUOTA_EXHAUSTED)\b"
                 r"|\bquota on this model\b", words, re.I):
        return False
    return (error.get("code") in THROTTLE_STATUSES or
            bool(re.search(r"\b(?:RATE_LIMIT_EXCEEDED|MODEL_CAPACITY_EXHAUSTED|RESOURCE_EXHAUSTED)\b"
                           r"|\brpc error: code = ResourceExhausted desc =", words)))


def turn_throttle(provider, error):
    """Recognize terminal provider refusals only, never words in an assistant reply."""
    if not isinstance(error, dict):
        return False
    if provider == "muse":
        # turn/start data.kind=overloaded is a local MSP server refusal.
        # The upstream HTTP status is only available from turn/retryScheduled.
        return False
    data = error.get("data", error)
    fields = data if isinstance(data, dict) else {}
    if provider == "antigravity":
        return antigravity_throttle(error, data, fields)
    if error.get("code") in THROTTLE_STATUSES:
        return True
    if provider == "grok":
        # The prompt completion enum differs from the RPC refusal's kind.
        if "errorKind" in fields:
            return fields["errorKind"] == "rate_limited"
        return fields.get("kind") in ("rate_limited", "global_rate_limit", "service_unavailable", "concurrency_limit")
    info = fields.get("codexErrorInfo")
    if info in ("rateLimitExceeded", "serverOverloaded"):
        return True
    return isinstance(info, dict) and any(
        isinstance(detail, dict) and detail.get("httpStatusCode") in THROTTLE_STATUSES for detail in info.values())


def turn_quota(provider, error):
    """Classify a provider's turn failure, never content from the transcript."""
    if not isinstance(error, dict) or error.get("code") in (401, 403):
        return False
    data = error.get("data", error)
    fields = data if isinstance(data, dict) else {}
    if provider == "muse":
        # MSP attaches this typed detail only to an exhausted quota.
        quota = fields.get("quota")
        return isinstance(quota, dict) and quota.get("limitKind") == "tierLimit"
    if provider == "codex" and fields.get("codexErrorInfo") is not None:
        return fields["codexErrorInfo"] == "usageLimitExceeded"
    if provider == "grok":
        kind = grok_quota_kind(fields)
        if kind is not None:
            return kind
    # Antigravity uses QUOTA_EXHAUSTED for a single model as well; the
    # reason alone says nothing about the remaining account credits.
    # Some ACP and older app-server errors only carry a human-readable diagnostic.
    # Match explicit provider phrases at the start. Other balances, 429s and
    # ambiguous throttling errors must leave the selected account alone.
    pattern = rf"^(?:{QUOTA_PHRASES[provider]})(?:[.!:]|$)"
    return any(isinstance(value, str) and re.match(pattern, _unmarked(value), re.I)
               for value in (error.get("message"), fields.get("message"), data))


# Each harness's own words for its account's exhausted usage at the start of a failure's message (never of reply
# text: turn_quota). Antigravity's account quota reads "Individual quota reached. ..." (agy 1.5.x).
QUOTA_PHRASES = {
    "antigravity": r"individual quota reached|out of (?:ai )?credits|your ai credits balance is too low to continue",
    "grok": r"usage limit reached|usage balance exhausted|out of credits",
    "codex": r"usage limit reached|you(?:'ve| have) (?:hit|reached) your usage limit",
    "muse": r"out of credits",
}

# A harness that says its account's limit as the turn's reply text rather than as a failure, and the whole of that
# notice. Only Antigravity does: "⚠ Individual quota reached. Please upgrade your subscription to increase your limits.
# Resets in 1h29m53s." (agy 1.5.x, in Glenn's transcript 2026-12-02, once per prompt written into the turn). Codex,
# Grok and Muse fail the turn with a typed limit (turn_quota). Reply text is the model's to write, so a phrase alone
# ("Out of credits.") is never a limit: only this notice, whole, with nothing before or after it.
_ANTIGRAVITY_NOTICES = (
    "individual quota reached. please upgrade your subscription to increase your limits.",
    "your ai credits balance is too low to continue.",
)
QUOTA_NOTICES = {
    "antigravity": (r"(?:" + "|".join(re.escape(text) for text in _ANTIGRAVITY_NOTICES) +
                    r")(?:\s+resets in\s+(?:\d{1,5}\s*[dhms]\s*){1,4}\.?)?"),
}
_ANTIGRAVITY_NOTICE_TAIL = re.compile(
    r"^(?:\s+(?:r(?:e(?:s(?:e(?:t(?:s(?:\s+(?:i(?:n(?:\s+(?:\d{1,5}\s*[dhms]?\s*){0,4}\.?)?)?)?)?)?)?)?)?)?)?)?\s*$",
    re.I,
)


# Antigravity's notice that Google wants the account verified before it serves it, said as the turn's reply text:
# "⚠ Verification Required" (agy 1.5.x, Emma's turns on 2026-12-09, every turn, after its Cloud Code calls answered
# 403 PERMISSION_DENIED, reason VALIDATION_REQUIRED, whose details carry the verification link: fixtures/
# antigravity-validation-required.json). Only with agy's warning sign before it, the whole reply at most
# VERIFY_NOTICE_LIMIT characters: the model's own words are never read as one.
VERIFY_NOTICE_HEADS = ("verification required", "verify your account to continue")
VERIFY_NOTICE_LIMIT = 4096
VERIFY_CODE = "account-verification"


def _unmarked(said):
    """The words without the warning sign and spaces a harness puts before a notice ("⚠ Individual quota ...")."""
    return said.strip().lstrip("\u26a0\ufe0f").strip()


def _may_be_antigravity_notice(said):
    """True while buffered ACP reply chunks may still form Antigravity's whole quota notice (QUOTA_NOTICES)."""
    stripped = said.lstrip()
    if not stripped:
        return len(said) <= 16
    unmarked = stripped.lstrip("\u26a0\ufe0f").lstrip()
    if not unmarked:
        return len(said) <= 16
    if len(said) - len(unmarked) > 16:
        return False
    low = unmarked.lower()
    for head in VERIFY_NOTICE_HEADS:
        if head.startswith(low):
            return True
        if low.startswith(head):
            return len(said) <= VERIFY_NOTICE_LIMIT
    for head in _ANTIGRAVITY_NOTICES:
        if head.startswith(low):
            return True
        if low.startswith(head):
            tail = low[len(head):]
            return len(tail) <= 64 and bool(_ANTIGRAVITY_NOTICE_TAIL.fullmatch(tail))
    return False


def quota_notice(harness, said, at):
    """The usage limit a harness said as reply text (QUOTA_NOTICES), or None: the text the harness gave at once (one
    ACP chunk, one Codex or Muse message) must be the whole notice. It is never shown as text: it is the turn's
    usage-limit, with the wait it names read against `at` (the time now, Unix seconds), so the server holds the account
    until then and the window draws its one "Out of credits" bubble (docs/driver-protocol.md), as Claude's does."""
    notice = QUOTA_NOTICES.get(harness)
    if notice is None or not isinstance(said, str):
        return None
    words = _unmarked(said)
    if not re.fullmatch(notice, words, re.I):
        return None
    return usage_limit(reset_in(words, at))


def verification_notice(harness, said):
    """Whether `said`, a whole reply as Antigravity gave it, is its notice that the account must be verified
    (VERIFY_NOTICE_HEADS): its warning sign, then one of those heads, and no more than VERIFY_NOTICE_LIMIT."""
    if harness != "antigravity" or not isinstance(said, str) or len(said) > VERIFY_NOTICE_LIMIT:
        return False
    stripped = said.strip()
    if not stripped.startswith("\u26a0"):
        return False
    low = _unmarked(stripped).lower()
    return any(low.startswith(head) for head in VERIFY_NOTICE_HEADS)


_LINK_IN_TEXT = re.compile(r"https://[^\s<>\[\]()\"'`]+")


def _verification_from(*texts):
    """Validation details found in a harness's own words or error data (antigravity_account.validation_details), or a
    google.com link in them, else None."""
    from .antigravity_account import _google_link, validation_details
    for said in texts:
        if isinstance(said, (dict, str, bytes)):
            found = validation_details(said)
            if found is not None:
                return found
    for said in texts:
        if isinstance(said, dict):
            said = json.dumps(said)
        if isinstance(said, str):
            for candidate in _LINK_IN_TEXT.findall(said):
                link = _google_link(candidate)
                if link and "support.google.com" not in link:
                    return {"url": link, "link_text": "Verify your account", "message": "Verify your account to continue.",
                            "learn_more_url": None, "learn_more_text": "Learn more"}
    return None


def account_verification(details=None):
    """The turn's failure when the provider wants the account verified: an account's state, like a sign-in or a usage
    limit, never the harness failing. Its cause and fix name no link: they reach the server's log and `who`. The link
    goes to the window alone, as the turn's text (tell_verification)."""
    failure = Failure("Google requires this Antigravity account to be verified before it answers.", "account-verification",
                      fix="Open the Verify your account link shown in this tab, finish the verification in the browser, "
                          "then send your message again.")
    failure.verification = details
    return failure


def _error_wants_verification(exc):
    """The validation details when an ACP prompt's failure is Google's VALIDATION_REQUIRED, {} when it says so with no
    details, else None."""
    err = getattr(exc, "rpc_error", None)
    texts = [str(exc)]
    if isinstance(err, dict):
        texts += [err.get("message"), err.get("data")]
    words = " ".join(json.dumps(t) if isinstance(t, (dict, list)) else str(t or "") for t in texts).lower()
    if "validation_required" not in words and "verify your account to continue" not in words:
        return None
    return _verification_from(*(t for t in texts[1:] if t is not None)) or {}


def verification_text(details, account=None):
    """What the person reads in the tab: why the AI does not answer, the verification link when Google gave one (a
    google.com https link, as validation_details keeps it), and what to do. Shown in the window only: the link carries
    a one-time sign-in token, so it is never logged nor said on the bus."""
    details = details or {}
    who = f"the account {account}" if account else "this account"
    said = details.get("message") or "Verify your account to continue."
    lines = [f"\u26a0 **Google requires {who} to be verified** before Antigravity will answer (Google says: \"{said}\")."]
    if details.get("url"):
        lines.append(f"[{details.get('link_text') or 'Verify your account'}]({details['url']})")
        lines.append("Open the link, finish the verification in your browser, then send your message again.")
    else:
        lines.append("Google gave no link nexus could read: open Antigravity, or https://accounts.google.com, signed in "
                     "as this account, finish the verification there, then send your message again.")
    if details.get("learn_more_url"):
        lines.append(f"[{details.get('learn_more_text') or 'Learn more'}]({details['learn_more_url']})")
    return "\n\n".join(lines)


async def tell_verification(turn, failure):
    """Show the person the verification the provider wants (verification_text) as the turn's text, in the window: the
    link from the failure's own words, else from the account's Cloud Code answer this turn read (antigravity_quota),
    else from one more such read now."""
    details = getattr(failure, "verification", None) or getattr(turn, "verification", None)
    if not (details and details.get("url")):
        try:
            await antigravity_quota(turn)
        except (OSError, ValueError, TypeError, KeyError):
            pass
        details = getattr(turn, "verification", None) or details
    turn.end()
    turn.block(verification_text(details, getattr(turn, "account", None)))


# Keep unknown or newly introduced plans out of the prompt path until their billing is known.
PAID_PLANS = {
    "codex": PERSONAL_PAID_PLANS | {"team", "selfservebusinessprolite", "business",
              "enterprise", "edu", "eduplus", "edupro"},
    "antigravity": {"googleaipro", "googleaiultra"},
    "grok": {"supergrok", "supergrokheavy", "supergrokpro", "premium", "xpremium+"},
}


def subscription(provider, *candidates):
    plans = {
        "".join(c for c in plan.lower() if c not in " _-"): plan
        for plan in candidates if isinstance(plan, str)
    }
    disallowed = {"free", "freetier", "googleaifree", "none", "api", "apikey",
                  "selfservebusinessusagebased", "enterprisecbpusagebased"}
    if disallowed.intersection(plans):
        raise Failure("This account does not report subscription billing for chat.", "no-credential", revoked=True)
    for name, plan in plans.items():
        if name in PAID_PLANS[provider]:
            return plan
    raise Failure("The provider did not identify a supported paid subscription. Check the account's plan.")


def uuid7():
    # MSP command IDs are millisecond-ordered UUIDv7, including on Python 3.11.
    return str(
        uuid.UUID(
            int=(int(time.time() * 1000) << 80)
            | (7 << 76)
            | (secrets.randbits(12) << 64)
            | (2 << 62)
            | secrets.randbits(62)
        )
    )


def text(value):
    return {"type": "text", "text": value}


# Images the person pasted (docs/driver-protocol.md "Pasted images"), as drivers/claude/src/images.ts reads them: each
# `incoming/<24 hex>/<name>` the prompt names, from the real --cwd alone, a regular file of one name that is a PNG,
# JPEG, GIF or WebP by its bytes; one past the limits scaled down to fit them (image_fit.py); the path stays in the text.
INCOMING = re.compile(r"(?:^|[^A-Za-z0-9_./-])incoming/([0-9a-f]{24})/")
IMAGE_BYTES = image_fit.IMAGE_BYTES
IMAGE_COUNT = 20
_SCALER = []


def host_scaler():
    """The machine's image tool (image_fit.system_scaler), found once."""
    if not _SCALER:
        _SCALER.append(image_fit.system_scaler())
    return _SCALER[0]


def image_type(data):
    if data[:8] == b"\x89PNG\r\n\x1a\n":
        return "image/png"
    if data[:3] == b"\xff\xd8\xff":
        return "image/jpeg"
    if data[:6] in (b"GIF87a", b"GIF89a"):
        return "image/gif"
    if data[:4] == b"RIFF" and data[8:12] == b"WEBP":
        return "image/webp"
    return None


def image_extent(data, kind):
    if kind == "image/png":
        return (int.from_bytes(data[16:20], "big"), int.from_bytes(data[20:24], "big")) if data[12:16] == b"IHDR" else None
    if kind == "image/gif":
        return (int.from_bytes(data[6:8], "little"), int.from_bytes(data[8:10], "little")) if len(data) >= 10 else None
    if kind == "image/webp":
        chunk = data[12:16]
        if len(data) < 30:
            return None
        if chunk == b"VP8X":
            return int.from_bytes(data[24:27], "little") + 1, int.from_bytes(data[27:30], "little") + 1
        if chunk == b"VP8 ":
            return int.from_bytes(data[26:28], "little") & 0x3FFF, int.from_bytes(data[28:30], "little") & 0x3FFF
        if chunk == b"VP8L" and data[20] == 0x2F:
            bits = int.from_bytes(data[21:25], "little")
            return (bits & 0x3FFF) + 1, ((bits >> 14) & 0x3FFF) + 1
        return None
    at = 2
    while at + 4 <= len(data):
        if data[at] != 0xFF:
            return None
        marker = data[at + 1]
        if marker == 0xFF:
            at += 1
            continue
        if marker in (0xD8, 0x01) or 0xD0 <= marker <= 0xD7:
            at += 2
            continue
        if marker in (0xD9, 0xDA):
            return None
        length = int.from_bytes(data[at + 2 : at + 4], "big")
        if length < 2:
            return None
        if 0xC0 <= marker <= 0xCF and marker not in (0xC4, 0xC8, 0xCC):
            return (int.from_bytes(data[at + 7 : at + 9], "big"), int.from_bytes(data[at + 5 : at + 7], "big")) \
                if at + 9 <= len(data) else None
        at += 2 + length
    return None


def pasted_images(prompt, cwd, scale=None):
    """[(relative path, media type, bytes)] of the images to give with `prompt`, why each other pasted image is not,
    and what the AI is told of each given scaled. Each is fitted to every limit (image_fit.fit_image) by `scale`
    (the machine's tool when None), its budget its share of image_fit.PROMPT_IMAGE_BYTES. The AI may change its
    workspace while this reads: each folder is held by descriptor, never through a link, and each file opened once,
    never through a link, and checked and read (at most one byte past the cap) on that handle."""
    images, refused, scaled = [], [], []
    try:
        root = Path(cwd).resolve(strict=True)
    except OSError:
        return images, refused, scaled
    starts = {}
    for m in INCOMING.finditer(prompt):
        starts.setdefault(m.group(1), []).append(m.start() + m.group(0).index("incoming/"))
    named, folders, read = [], {}, []
    held = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW
    try:
        for hex_name, at in starts.items():
            try:
                fd = os.open(root, os.O_RDONLY | os.O_DIRECTORY)
                for part in ("incoming", hex_name):
                    try:
                        child = os.open(part, held, dir_fd=fd)
                    finally:
                        os.close(fd)
                    fd = child
                folders[hex_name] = fd
                names = sorted(os.listdir(fd))
            except OSError:
                continue
            for name in names:
                relative = f"incoming/{hex_name}/{name}"
                where = [s for s in at if prompt.startswith(relative, s)]
                if not name.startswith(".") and where:
                    named.append((where[0], relative, hex_name, name))
        for _, relative, hex_name, name in sorted(named):
            try:
                with open(os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=folders[hex_name]), "rb") as f:
                    st = os.fstat(f.fileno())
                    if not stat.S_ISREG(st.st_mode) or st.st_nlink != 1:
                        continue
                    data = f.read(image_fit.PASTE_BYTES + 1)
            except OSError:
                continue
            kind = image_type(data)
            if kind is None:
                continue
            if len(data) > image_fit.PASTE_BYTES:
                refused.append(f"{relative} is {st.st_size} bytes, past the {image_fit.PASTE_BYTES} a pasted file may be")
                continue
            size = image_extent(data, kind)
            if not size or not size[0] or not size[1]:
                refused.append(f"{relative} is a damaged {kind[6:].upper()}: no size could be read")
            elif len(read) >= IMAGE_COUNT:
                refused.append(f"{relative} is past the {IMAGE_COUNT} images one prompt gives")
            else:
                read.append((relative, kind, data, size))
    finally:
        for fd in folders.values():
            os.close(fd)
    if scale is None and any(max(size) > image_fit.FIT_SIDE or len(data) > image_fit.IMAGE_BYTES
                             for _, _, data, size in read):
        scale = host_scaler()
    budget = min(image_fit.IMAGE_BYTES, image_fit.PROMPT_IMAGE_BYTES // max(1, len(read)))
    for relative, kind, data, size in read:
        fit = image_fit.fit_image(data, kind, size, budget, scale, image_type, image_extent)
        if isinstance(fit, str):
            refused.append(f"{relative} could not be given as an image: {fit}")
            continue
        out, out_kind, out_size, was_scaled = fit
        if was_scaled:
            scaled.append(f"{relative} is {size[0]} x {size[1]} pixels and {len(data)} bytes; it was attached scaled to "
                          f"{out_size[0]} x {out_size[1]} ({out_kind[6:].upper()}, {len(out)} bytes), "
                          "and the file is the original")
        images.append((relative, out_kind, out))
    return images, refused, scaled


def with_images(turn, takes_images, prompt=None):
    """The prompt's text, with a line for each pasted image given scaled and each not given as one; and the images to
    give. Each one not given is also told to the person, as a notice (an error line with no turn)."""
    source = turn.prompt if prompt is None else prompt
    images, refused, scaled = pasted_images(source, turn.args.cwd)
    if images and not takes_images:
        refused += [f"{relative}: this harness takes no images from nexus" for relative, _, _ in images]
        images, scaled = [], []
    for why in refused:
        emit_notice(f"A pasted image was not given to {turn.harness} as an image: {why}.")
    notes = "".join(f"\n(nexus: {why}.)" for why in scaled) + "".join(
        f"\n(nexus: {why}; it was not attached as an image. Open the file to see it.)" for why in refused)
    return source + ("\n" + notes if notes else ""), images


def emit_notice(cause):
    from .driver import emit
    emit("error", code="other", cause=cause, fix="The AI was told the file's path and why.")


async def session(call, fresh, resume, session_id, notify, began=None):
    """The conversation session_id resumed, or a new one when there is none or the harness has lost it; `began`, if
    given, is called when a new one is opened."""
    if session_id:
        try:
            return await call(*resume)
        except Failure as error:
            if error.code != "session-not-found":
                raise
            notify()
    if began:
        began()
    return await call(*fresh)


def owe_instructions(turn):
    """Grok and Muse have no system prompt: the AI's standing instructions go with the first prompt of a conversation
    the driver began, and with no other (Johnny, 2026-12-01: sent with every prompt, the whole startup text sat in front
    of each delivered bus message, and the turn grew until it compacted mid-work). The conversation keeps them; a
    resumed one has them already."""
    def began():
        turn.instructions_owed = True
    turn.instructions_owed = False
    return began


def take_instructions(turn):
    """Whether this prompt carries the standing instructions: the first prompt of a conversation the driver began."""
    owed = getattr(turn, "instructions_owed", False)
    turn.instructions_owed = False
    return owed


async def refresh_choices(rpc, provider, account, captured):
    try:
        return await session_catalog(provider, account, lambda: listed_catalog(rpc, provider), captured=captured)
    except (Failure, OSError, ValueError, KeyError, TypeError):
        logging.warning("%s did not provide a new model catalog", provider)
        return next(iter(read_cache(account_path(provider, account)).get("order", [])), None)


def _instant(value):
    """A time Grok's billing gives, as Unix seconds: an RFC 3339 string, or a number of seconds or milliseconds."""
    if isinstance(value, bool):
        return None
    if isinstance(value, (int, float)):
        return value / 1000 if value > 1e11 else value
    if isinstance(value, str):
        try:
            return datetime.fromisoformat(value).timestamp()
        except ValueError:
            return None
    return None


async def antigravity_quota(turn):
    """Best-effort Cloud Code quota lookup using the active account's OAuth token."""
    home = getattr(turn, "account_home", None)
    if not home:
        return
    from .antigravity_account import (
        QuotaUnauthorized, ValidationRequired, fetch_cloud_code_quota, read_oauth_token, use_g1_credits_enabled,
    )
    token, expired = read_oauth_token(home)
    if not token or expired:
        return
    use_g1 = use_g1_credits_enabled(home)
    try:
        info = await asyncio.to_thread(fetch_cloud_code_quota, token, timeout=3.0, use_g1_credits=use_g1)
    except ValidationRequired as exc:
        # Google wants the account verified: its link is kept for the window (tell_verification), never logged.
        turn.verification = exc.details
        return
    except (OSError, ValueError, KeyError, TypeError, QuotaUnauthorized, TimeoutError):
        return
    buckets = info.get("buckets", ())
    for row in buckets:
        turn.quota(row["minutes"], row["used_percent"], row.get("model", ""))
    active_model = getattr(turn, "model", None) or ""
    matched_reset = next(
        (row["reset_at"] for row in buckets
         if active_model and row.get("model") == active_model
         and row.get("used_percent", 0) >= 100 and row.get("reset_at", 0) > 0),
        0,
    )
    resets = matched_reset or int(info.get("reset_at") or 0)
    if resets > 0 and (turn.resets_at is None or resets > turn.resets_at):
        turn.resets_at = resets


async def antigravity_reset_query(rpc, turn):
    await antigravity_quota(turn)


def grok_quota(turn, billing):
    """Grok's included usage, from the `_x.ai/billing` answer the driver already reads for the subscription tier.
    grok 1.0.88 answers `BillingConfigResponse {config, on_demand_enabled, subscription_tier}`, its `config` a
    `BillingConfig` whose `creditUsagePercent` is the share of the plan's included credits used in `currentPeriod`
    (`UsagePeriod {start, end}`); its usage modal reads it as "Weekly limit left" or "Monthly limit" (strings of
    xai-grok-shell's extensions/billing.rs and the pager, grok-1.0.88). The window is the period's length: about a week
    is the weekly window, about a month the monthly one. A config without both is no reading, and nothing is said."""
    config = billing.get("config") if isinstance(billing, dict) else None
    if not isinstance(config, dict):
        return
    used, period = config.get("creditUsagePercent"), config.get("currentPeriod")
    if type(used) not in (int, float) or not isinstance(period, dict):
        return
    start, end = _instant(period.get("start")), _instant(period.get("end"))
    if start is None or end is None or end <= start:
        return
    days = (end - start) / 86400
    minutes = 10080 if 6.5 <= days <= 7.5 else 43200 if 27.5 <= days <= 31.5 else round(days * 1440)
    turn.quota(minutes, used)
    # The period used up resets when it ends: that is when the credits come back. Nothing else is read as a reset.
    turn.resets_at = int(end) if used >= 100 and 0 < end <= 2**53 else None
    # Used up with no on-demand billing to run on: the account is out of credits (Turn.grok_refused). With on-demand
    # billing on, the owner pays for usage past the plan (AGENTS.md, extra usage), so nothing is claimed.
    turn.credits_out = used >= 100 and billing.get("on_demand_enabled") is not True


def codex_quota(turn, limits):
    if isinstance(limits, dict) and limits.get("limitId") in (None, "codex"):
        resets = None
        for key in ("primary", "secondary"):
            window = limits.get(key)
            if isinstance(window, dict):
                turn.quota(window.get("windowDurationMins"), window.get("usedPercent"))
                # A window used up says when it resets (Codex's RateLimitWindow resetsAt, Unix seconds): the latest of
                # them is when the credits come back. Nothing else is read as a reset time.
                used, at = window.get("usedPercent"), window.get("resetsAt")
                if (type(used) in (int, float) and used >= 100 and type(at) is int and 0 < at <= 2**53
                        and (resets is None or at > resets)):
                    resets = at
        turn.resets_at = resets


def uncached(total, *cached):
    """The input not read from or written to a cache, where the harness's input count holds the cached tokens too."""
    if type(total) is not int:
        return None
    return max(0, total - sum(c for c in cached if type(c) is int))


def codex_usage(turn, usage):
    """A thread/tokenUsage/updated of the turn: `last` is one model call's counts, OpenAI's way, the cached input
    inside inputTokens (fixtures/codex-0.167.2-steer-late.json). `total` is the thread's cumulative token sum, and
    `modelContextWindow` is the active context window size. Codex reports no cost."""
    if not isinstance(usage, dict):
        return
    meter = turn.current_meter()
    last = usage.get("last")
    total = usage.get("total")
    last_inp = last_out = last_read = last_write = None
    if isinstance(last, dict):
        last_read, last_write = last.get("cachedInputTokens"), last.get("cacheWriteInputTokens")
        last_inp = uncached(last.get("inputTokens"), last_read, last_write)
        last_out = last.get("outputTokens")
        turn.tokens(last_inp, last_out, last_read, last_write, meter=False)
        meter.set_context(last.get("totalTokens"), usage.get("modelContextWindow"))
    else:
        meter.set_context(None, usage.get("modelContextWindow"))
    if isinstance(total, dict):
        read, write = total.get("cachedInputTokens"), total.get("cacheWriteInputTokens")
        meter.set_total_tokens(uncached(total.get("inputTokens"), read, write), total.get("outputTokens"), read, write)
    elif isinstance(last, dict):
        meter.add_tokens(last_inp, last_out, last_read, last_write)


def acp_usage(turn, usage, *, replace_live=False):
    """The token counts of an ACP prompt's result: Antigravity's `usage` (cachedWriteTokens,
    fixtures/antigravity-1.5.16-subagent-cancel.json), Grok's `_meta.usage` (cacheCreationTokens, its turn_completed's
    `usage` alike). Each counts the cached input inside inputTokens (Grok's headless-mode guide: ACP
    `_meta.usage.inputTokens` is the full prompt sum)."""
    if isinstance(usage, dict):
        read = usage.get("cachedReadTokens")
        write = usage.get("cachedWriteTokens", usage.get("cacheCreationTokens"))
        inp = uncached(usage.get("inputTokens"), read, write)
        out = usage.get("outputTokens")
        turn.tokens(inp, out, read, write, meter=not replace_live)
        if replace_live:
            turn.current_meter().commit_live_tokens(inp, out, read, write)
    elif replace_live:
        turn.current_meter().finalize_live_tokens()


def grok_models(turn, data, *, prefer_current=False):
    """Captures Grok's per-model context window sizes from `models` or `_x.ai/models/update` payloads."""
    if not isinstance(data, dict):
        return
    meter = turn.current_meter()
    windows = {}
    for row in data.get("availableModels") or ():
        if not isinstance(row, dict):
            continue
        mid = row.get("modelId")
        meta = row.get("_meta")
        win = meta.get("totalContextTokens") if isinstance(meta, dict) else None
        if isinstance(mid, str) and mid and type(win) is int and win > 0:
            windows[mid] = win
    if windows:
        meter.set_model_windows(windows)
    current = data.get("currentModelId")
    if isinstance(current, str) and current:
        turn.current_model_id = current
    model_id = (current if prefer_current and isinstance(current, str) and current else None) or (
        turn.model or getattr(turn, "session_model", None) or getattr(turn, "current_model_id", None))
    if model_id:
        meter.apply_model_window(model_id)


class CodexAgents:
    """The agents a Codex turn spawned that have work running (models/RpcChildAgents.tla).

    Codex reports them on the spawning thread. Its multi-agent v2 (0.16x) writes a subAgentActivity item for each
    spawn ("started"), each message or task given to an agent ("interacted"), and each agent's turn that ends
    ("completed", "interrupted"); the older collaboration tools write a collabAgentToolCall item with each target's
    status. A spawned agent's own thread may also report its turns. An agent counts from its start until one of
    those says it ended; an end Codex never reports leaves it counted until the turn ends, when the driver reaps
    the app server and every agent with it (Turn.run then reports zero). The agents of a spawned agent count too."""

    RUNNING = {"pendingInit", "running"}

    def __init__(self, root):
        self.root = root
        self.family = {root}
        self.running = set()
        self.named = {}     # each agent's path as Codex gave it at its spawn (agentPath, "/root/hostname"): its label
        self.models = {}    # each agent's (model, reasoningEffort) as its spawn's subAgentActivity gave them (/agents)
        self.calls = set()  # (thread, item) of commands still in their exec_command call (codex_programs)

    def mark(self, child, running, path=None, model=None, effort=None):
        if isinstance(child, str) and child != self.root:
            self.family.add(child)
            (self.running.add if running else self.running.discard)(child)
            if running and isinstance(path, str) and path:
                self.named.setdefault(child, path)
            if running and (isinstance(model, str) and model or isinstance(effort, str) and effort):
                was = self.models.get(child, ("", ""))
                self.models[child] = (model if isinstance(model, str) and model else was[0],
                                      effort if isinstance(effort, str) and effort else was[1])

    def labels(self):
        """What each running agent works on, as Codex named it: its agentPath; "" where it gave none."""
        return [self.named.get(child, "") for child in sorted(self.running)]

    def runs(self):
        """Each running agent's (model, effort), as its subAgentActivity gave them; "" where it gave none."""
        return [self.models.get(child, ("", "")) for child in sorted(self.running)]

    def update(self, method, params):
        """Takes one notification from the app server; returns the number of agents running."""
        thread = params.get("threadId")
        if not isinstance(thread, str) or thread not in self.family:
            return len(self.running)
        item = params.get("item") if method == "item/completed" else None
        if isinstance(item, dict) and item.get("type") == "subAgentActivity":
            kind = item.get("kind")
            if kind in ("started", "interacted", "completed", "interrupted"):
                self.mark(item.get("agentThreadId"), kind in ("started", "interacted"), item.get("agentPath"),
                          item.get("model"), item.get("reasoningEffort"))
        elif isinstance(item, dict) and item.get("type") == "collabAgentToolCall":
            states = item.get("agentsStates")
            for child, state in (states.items() if isinstance(states, dict) else ()):
                if isinstance(state, dict):
                    self.mark(child, state.get("status") in self.RUNNING)
        elif thread != self.root and method == "turn/started":
            self.mark(thread, True)
        elif thread != self.root and method in ("turn/completed", "thread/closed"):
            self.mark(thread, False)
        return len(self.running)



def codex_programs(turn, agents, method, params):
    """The AI's own background programs Codex runs (driver.Turn.program): its shell, exec_command, runs a command that
    has not ended within the call's yield on in the background and answers with its session; the turn may end while it
    runs. Codex writes every command's commandExecution item at item/started (inProgress) and again at item/completed
    when it ends, after the turn's end if it outlives it (fixtures/codex-0.167.2-background-program.json); nothing
    marks the yield itself. So a command counts only once its call has returned with it still running: its thread's
    model speaks again (a reasoning or agentMessage item starts there, which the model does only once every call of
    its last response has its answer) or its thread's turn ends, while the command runs. A command that ends within
    its call, almost all of them, never counts (Glenn, 2026-12-01: "phantom flashes of cells in the knight rider bar
    for a few frames": each command Stella ran was a cell for the moments it ran; models/RpcChildAgents.tla
    ForegroundNeverCounted). A command of a spawned agent counts too. Muse and Grok run none: Nexus gives them no
    shell of their own, and the served project_shell ends each command, its process group with it, before the call
    returns."""
    item = params.get("item")
    thread = params.get("threadId")
    if not isinstance(thread, str) or thread not in agents.family:
        return
    if (method in ("item/started", "item/completed") and isinstance(item, dict)
            and item.get("type") == "commandExecution" and isinstance(item.get("id"), str)):
        key = (thread, item["id"])
        if method == "item/started" and item.get("status") == "inProgress":
            agents.calls.add(key)
        else:
            agents.calls.discard(key)
            turn.program(key, False)
    elif ((method == "item/started" and isinstance(item, dict) and item.get("type") in CODEX_SAMPLED)
            or method == "turn/completed"):
        for key in sorted(k for k in agents.calls if k[0] == thread):
            agents.calls.discard(key)
            turn.program(key, True)


# The items Codex starts on a thread only when its model samples again, after every call of its last response returned.
CODEX_SAMPLED = ("reasoning", "agentMessage")


class MuseAgents:
    """The child agents a Muse turn runs (models/RpcChildAgents.tla).

    Muse puts each on the root session's transcript, a sub-agent's own sub-agents among them, as an item of kind
    "subagent" (or "reminderChild", a reminder agent running its own model turns), with item/started, item/updated
    and item/completed each carrying the whole item (its MSP schema, muse schema generate-json-schema). An item
    counts while its status is "inProgress"; any other status, or its item/completed, ends it. A sub-agent's item
    also ends at its controlStatus: Muse 1.4.25 keeps the item inProgress once the child's result is ready
    (fixtures/muse-1.4.25-subagent-wait.json), so it counts only while accepted, starting, running or closing
    (Muse 1.4.25's SubagentControlStatus), and ends when a sub-agent tool call naming it is answered target_missing:
    Muse no longer knows it, so it runs nothing, whatever its item said last (spawn_slots.disowned). A child Muse marks
    recoveryPending runs nothing: its runtime ended with the
    host it ran on (recovery_available, runtime_restarted_without_live_child_handle, wake_policy do_not_wake), Muse
    resumes it only when told to, and the driver closes it (muse_recovered, models/MuseRoster.tla). An end
    Muse never reports leaves it counted until the turn ends, when the driver reaps the host and every agent with it
    (Turn.run then reports zero). A Muse AI with the served tools starts sub-agents with Muse's subagent_spawn
    (muse_account.chat_command); the reminder roster is empty, so it starts no reminder agent.

    A spawn Muse admitted and then failed to start leaves an item at accepted (or starting) that no update follows
    (Aurora, 2026-12-21: after Muse resumed her session from an older checkpoint, each spawn whose reused id collided
    with an owner it still held failed with "owner attempt predecessor conflicts with the durable admission", and 32
    such children showed as running pips). Muse's stream gives no sure tie from the failed subagent_spawn call to its
    item: the item carries no call id, and the spawn's id and task_ref come only in a spawn's answer that succeeded
    (fixtures/muse-1.4.25-subagent-wait.json). So the driver keeps each open call with the items first seen while it
    was open whose agentPath is main/<the call's task_name>/<n> (spawns), and a call that fails stalls the one such
    item, when it is still accepted or starting (_spawned; models/RpcChildAgents.tla ReadCall). A call is tied, and
    its failure stalls nothing, when another call of its task_name started earlier in the same turn, open still or
    answered (tied, named): either could take the other's child for its own (OwnChildOnly). Otherwise the driver's
    stall timer stands for it, as for Antigravity's (child_stall_seconds, check_stalls): a child still accepted or
    starting whose controlStatus has not changed for child_stall_seconds is stalled. Either way it is still counted
    here but no live pip, and it comes back only when its controlStatus changes: Muse sends an item again unchanged
    (the same fixture, its messages 10 and 11), which is no step. An item left accepted may also be a healthy child
    slow to start, which that change shows. A child that runs never stalls here: Muse sends no update while one works,
    so quiet is no sign (StalledWaits)."""

    KINDS = {"subagent", "reminderChild"}
    METHODS = {"item/started", "item/updated", "item/completed"}
    RUNNING = {"accepted", "starting", "running", "closing"}
    # The control statuses of a child Muse admitted and has not started: one that stays at them stalls.
    WAITING = {"accepted", "starting"}

    def __init__(self, *, model="", effort="", role_models=None, stall_seconds=None, clock=None):
        self.stall_seconds = child_stall_seconds() if stall_seconds is None else stall_seconds
        self.clock = clock      # the time now, seconds; None: monotonic, read at each call
        self.waiting = {}       # item id: when its controlStatus last changed, while it is accepted or starting
        self.status = {}        # running item id: its controlStatus as last read (None where its item gave none)
        self.stalled = set()    # running item ids shown stalled
        self.spawns = {}        # an open subagent_spawn call's item id: (its task_name, [(item id, agentPath) of each
                                # subagent item under main/<task_name>/ first seen since the call started])
        self.tied = set()       # open spawn calls whose failure stalls nothing: another call of their task_name
                                # started earlier in this turn
        self.named = set()      # the task_names of this turn's spawn calls, open or answered
        self.running = {}   # item id: its agentPath as Muse gave it ("main/hostname/1"), never its objective (a prompt)
        self.ids = {}       # item id: the child's subagentId, where its item gave one
        self.models = {}    # item id: (model, effort) from the item, its role definition, or the parent session
        self.parent_model = model if isinstance(model, str) else ""
        self.parent_effort = effort if isinstance(effort, str) else ""
        from .muse_account import SUBAGENT_ROLES
        self.role_models = dict(SUBAGENT_ROLES if role_models is None else role_models)

    def set_parent(self, model="", effort=""):
        if isinstance(model, str):
            self.parent_model = model
        if isinstance(effort, str):
            self.parent_effort = effort

    def _resolve_run(self, item, prev=("", "")):
        rep_model = item.get("modelId") if isinstance(item.get("modelId"), str) and item.get("modelId") else (
            item.get("model") if isinstance(item.get("model"), str) and item.get("model") else "")
        rep_effort = (
            item.get("reasoningEffort")
            if isinstance(item.get("reasoningEffort"), str) and item.get("reasoningEffort")
            else (item.get("effort") if isinstance(item.get("effort"), str) and item.get("effort") else "")
        )
        role = item.get("role") if isinstance(item.get("role"), str) and item.get("role") else ""
        if not role and item.get("kind") == "subagent" and isinstance(item.get("agentPath"), str):
            parts = [p for p in item["agentPath"].split("/") if p]
            if len(parts) >= 2 and parts[-2] in self.role_models:
                role = parts[-2]
        if role in self.role_models:
            role_model, role_effort = self.role_models[role]
        else:
            role_model, role_effort = self.parent_model, self.parent_effort
        model = rep_model or prev[0] or role_model
        effort = rep_effort or prev[1] or (role_effort if not rep_model or rep_model == role_model else "")
        return (model, effort)

    def update(self, method, params):
        """Takes one notification on the turn's session; returns the number of agents running."""
        item = params.get("item")
        gone = spawn_slots.disowned(method, item)
        if gone is not None:
            for key in [k for k, child in self.ids.items() if child == gone]:
                self.running.pop(key, None)
                self.models.pop(key, None)
                self.ids.pop(key, None)
        kind = item.get("kind") if isinstance(item, dict) else None
        first = False       # this notification is the first sight of a running item
        if method in self.METHODS and isinstance(kind, str) and kind in self.KINDS:
            key = item.get("itemId")
            if isinstance(key, str):
                # A controlStatus that is no text is no status this driver knows: it ends a sub-agent's item.
                status = item.get("controlStatus") if kind == "subagent" and "controlStatus" in item else None
                live = method != "item/completed" and item.get("status", "inProgress") == "inProgress"
                if live and kind == "subagent" and "controlStatus" in item:
                    live = isinstance(status, str) and status in self.RUNNING
                if live:
                    first = key not in self.running
                    path = item.get("agentPath")
                    self.running[key] = path if isinstance(path, str) else self.running.get(key, "")
                    self.models[key] = self._resolve_run(item, self.models.get(key, ("", "")))
                    if isinstance(item.get("subagentId"), str):
                        self.ids[key] = item["subagentId"]
                    # Only a controlStatus that changed is a step: Muse sends an item again unchanged, and that
                    # neither brings a stalled child back nor restarts the wait of one still to start.
                    if first or self.status.get(key) != status:
                        self.stalled.discard(key)
                        if status in self.WAITING:
                            self.waiting[key] = self.now()
                        else:
                            self.waiting.pop(key, None)
                    self.status[key] = status
                else:
                    self.running.pop(key, None)
                    self.models.pop(key, None)
                    self.ids.pop(key, None)
        self._spawned(method, item, first)
        for gone in (self.waiting, self.status):
            for key in [k for k in gone if k not in self.running]:
                del gone[key]
        self.stalled &= self.running.keys()
        return len(self.running)

    def _spawned(self, method, item, first=False):
        """The AI's subagent_spawn calls, and the one item a failed call stalls (models/RpcChildAgents.tla CallStart,
        ReadAgent, ReadCall). A call is open from its item/started to its item/completed, and holds the sub-agent
        items first seen in that window (first: an item this tracker did not already count, on its item/started) whose
        agentPath is main/<task_name>/ for the call's task_name. A call that fails stalls, for display only, the one
        item it holds whose path is main/<task_name>/<n>, when that item is still accepted or starting. A tied call
        stalls nothing: one whose task_name another call of this turn already had, open still or answered, and every
        call of that name open beside it (a refused call beside an admitted one would otherwise stall its sibling's
        healthy child, and so would a call that fails after an earlier one's item came late). Nor does a call with no
        usable task_name (none, or one holding "/", which could name a grandchild's path). The stall timer stands for
        all of those. Every open call and name is dropped at a turn's end, so a call whose completion never comes
        holds nothing."""
        if method == "turn/completed":
            self.spawns.clear()
            self.tied.clear()
            self.named.clear()
            return
        if method not in self.METHODS or not isinstance(item, dict) or not isinstance(item.get("itemId"), str):
            return
        key = item["itemId"]
        if item.get("kind") == "subagent":
            path = item.get("agentPath")
            if method == "item/started" and first and isinstance(path, str):
                for task, started in self.spawns.values():
                    if task is not None and path.startswith(f"main/{task}/"):
                        started.append((key, path))
            return
        if item.get("kind") != "toolCall" or item.get("tool") != "subagent_spawn":
            return
        if method == "item/started":
            if key in self.spawns:
                return      # sent again: the call is open already, and keeps its window
            try:
                args = json.loads(item.get("args") or "{}")
            except (TypeError, ValueError, RecursionError):
                args = None
            task = args.get("task_name") if isinstance(args, dict) else None
            task = task if isinstance(task, str) and task and "/" not in task else None
            if task is not None:
                if task in self.named:
                    self.tied.add(key)
                    self.tied.update(other for other, (named, _) in self.spawns.items() if named == task)
                self.named.add(task)
            self.spawns[key] = (task, [])
        elif method == "item/completed":
            task, started = self.spawns.pop(key, (None, []))
            tied = key in self.tied
            self.tied.discard(key)
            if task is None or tied or item.get("status") != "failed":
                return
            prefix = f"main/{task}/"
            mine = {child for child, path in started if re.fullmatch(r"[0-9]+", path[len(prefix):])}
            if len(mine) == 1 and next(iter(mine)) in self.waiting:
                self.stalled.add(next(iter(mine)))

    def now(self):
        return (self.clock or monotonic)()

    def check_stalls(self):
        """Marks stalled each child still accepted or starting whose controlStatus has not changed for stall_seconds
        (the driver's timer, Turn._stall_check). Returns whether any changed."""
        now, changed = self.now(), False
        for key, since in self.waiting.items():
            if key not in self.stalled and now - since >= self.stall_seconds:
                self.stalled.add(key)
                changed = True
        return changed

    def next_stall_at(self):
        """When the timer next looks (this clock): the next waiting child that would be stalled with no change
        meanwhile; None when none waits."""
        due = [since + self.stall_seconds for key, since in self.waiting.items() if key not in self.stalled]
        return min(due) if due else None

    def stalled_count(self):
        return len(self.stalled & self.running.keys())

    def _order(self):
        """The running agents, live first, then the stalled: the count the driver writes leaves the stalled out."""
        return ([key for key in self.running if key not in self.stalled]
                + [key for key in self.running if key in self.stalled])

    def labels(self):
        """What each running agent works on, as Muse named it: its agentPath; "" where it gave none. Live ones
        first."""
        return [self.running[key] for key in self._order()]

    def runs(self):
        """Each running agent's (model, effort), in the order of labels()."""
        return [self.models.get(key, ("", "")) for key in self._order()]

# Muse's control statuses that end a child: its result is ready, or it is closed. Every other status, a status this
# driver does not know among them (the enum is open), is a child that holds one of the root's execution slots
# (agents.execution_capacity, 8 with the root's own unless configured): Muse 1.4.25 refuses a spawn with
# root_capacity_exhausted while they are full.
MUSE_ENDED = {"resultReady", "closed"}
def muse_close_reason(ended=None):
    """What a closed child's reason tells the AI (subagent/close): its host ended, and why, as this driver knows it
    (Turn.host_ended); with none, the host was this driver's first, and before it nexus or this AI's driver was started
    again: a real restart, and the only one that says so."""
    why = f"nexus ended it because {ended}" if ended else "nexus or this AI's driver was started again"
    return (f"nexus closed this sub-agent: its runtime ended when the Muse host it ran on stopped ({why}). "
            "Spawn it again to run its work.")


MUSE_CLOSE_REASON = muse_close_reason()


async def muse_close(rpc, sid, child, reason=MUSE_CLOSE_REASON):
    """Owner-closes the child (subagent/close): its slot in the root's pool is freed and its item ends. A refusal is
    logged with its cause and the next host start tries again (muse_sweep); it never fails the AI's turn."""
    try:
        await rpc.call("subagent/close", {"commandId": uuid7(), "sessionId": sid, "subagentId": child,
                                          "reason": reason})
    except Failure as error:
        logging.warning("muse: could not close the sub-agent %s, whose runtime ended with its host: %s", child, error)
        return False
    return True


async def muse_sweep(rpc, sid, slots=None, ended=None):
    """Run at every start of a Muse host, before any turn: closes each child the session's roster holds that has not
    ended (models/MuseRoster.tla Sweep). Muse runs its sub-agents in the host's own process, so at a host's start none
    is running, whatever the roster says. Muse 1.4.25 keeps holding a root slot for each of them: one still
    accepted, starting or running until its recovery scan, which runs after session/resume answers (and passes over a
    child that was never bound to a session), and then one recoveryPending until something waits on it. Aurora's
    spawns were refused root_capacity_exhausted all evening of 2026-11-30 by children of hosts that had stopped at
    15:25 and 15:54. Before `muse serve` starts on a resumed session, `muse_account.settle_session_subagents` also
    records `status_updated` (`"closed"`) in `session.jsonl` for unfinished children so `recoveryPending` rows whose
    `owner_state` is already `"closed"` (`owner_already_closed`, re-f1cfac82) never stay counted against the root pool.
    A child this sweep cannot close stays a holder of `slots` (spawn_slots.SpawnSlots). Returns the children
    closed."""
    try:
        listed = await rpc.call("subagent/list", {"sessionId": sid})
    except Failure as error:
        logging.warning("muse: could not read the sub-agent roster at the host's start: %s", error)
        return []
    rows = listed.get("subagents") if isinstance(listed, dict) else None
    if not isinstance(rows, list):
        logging.warning("muse: the sub-agent roster at the host's start was not a list of sub-agents: %r", listed)
        return []
    closed = []
    for row in rows:
        child = row.get("subagentId") if isinstance(row, dict) else None
        if isinstance(child, str) and row.get("controlStatus") not in MUSE_ENDED:
            if await muse_close(rpc, sid, child, muse_close_reason(ended)):
                closed.append(child)
            elif slots is not None:
                slots.update("item/updated", {"item": {**row, "kind": "subagent"}})
    if closed:
        logging.warning("muse: closed %d sub-agent%s left from the host's last run, whose runtime ended with it: %s",
                        len(closed), "" if len(closed) == 1 else "s", ", ".join(closed))
    return closed


async def muse_recovered(rpc, sid, method, params, ended=None):
    """A child Muse reports recoveryPending is one whose host stopped under it (its recovery scan, which may come after
    muse_sweep read the roster): the driver closes it at once, so its slot is free for the next spawn
    (models/MuseRoster.tla NoticeClose). Returns whether it closed one."""
    item = params.get("item") if method in MuseAgents.METHODS else None
    if (isinstance(item, dict) and item.get("kind") == "subagent" and item.get("controlStatus") == "recoveryPending"
            and isinstance(item.get("subagentId"), str)):
        return await muse_close(rpc, sid, item["subagentId"], muse_close_reason(ended))
    return False


async def muse_say(rpc, turn, tid, line):
    """Steers one line of the driver's own into the running turn tid; returns whether Muse took it in (it refuses a
    turn that has ended)."""
    try:
        await rpc.call("turn/steer", {"commandId": uuid7(), "sessionId": turn.sid, "expectedTurnId": tid,
                                      "input": [text(line)]})
    except Failure as error:
        logging.warning("muse: the turn did not take the driver's line (%s): %s", error, line.split("\n", 1)[0])
        return False
    return True


async def muse_slots(rpc, turn, method, params, tid=None):
    """The AI's sub-agent slots (spawn_slots.SpawnSlots, models/SpawnSlots.tla), on one notification of its session:
    a refused spawn is logged and answered in the running turn tid with who holds the slots; a holder that ends while
    a refusal stands frees one, and the AI is told in the running turn, or, when there is none or it does not take
    the line, at its next turn's start (muse_turn)."""
    slots = getattr(turn, "slots", None)
    event = slots.update(method, params) if slots is not None else None
    if event == "refused":
        logging.warning("muse: a sub-agent spawn was refused root_capacity_exhausted. %s",
                        slots.readout().replace("\n", " "))
        if tid:
            await muse_say(rpc, turn, tid, slots.refusal())
    elif event == "freed":
        said = bool(tid) and await muse_say(rpc, turn, tid, spawn_slots.FREE)
        slots.told(said)
        logging.warning("muse: a sub-agent slot freed after a refused spawn; the AI is told %s",
                        "now" if said else "at its next turn")
    elif event == "stuck":
        # The one trigger of the stuck line (models/SpawnSlots.tla Conflict): a spawn failed with Muse's admission
        # conflict on this host, the first that did. Said now when a turn is open and takes it; else owed to the next
        # turn on this host (muse_owed), and lost if the host ends first: the next such failure says it again.
        said = bool(tid) and await muse_say(rpc, turn, tid, spawn_slots.stuck_line(slots.limit))
        if said:
            slots.stuck_said()
        logging.warning("muse: a sub-agent spawn failed with Muse's admission conflict (%s): Muse does not release its "
                        "slot. The AI is told to stop spawning and ask for a fresh session %s", spawn_slots.CONFLICT,
                        "now" if said else "at its next turn on this host; if the host ends first it is not told, "
                        "and the next such failure says it")


async def muse_owed(rpc, turn, tid):
    """At a turn's start: the free-slot line the AI is owed (a slot freed after a refused spawn while no turn took the
    line) is steered into it; one the turn does not take waits for the next (models/SpawnSlots.tla Start). So is the
    stuck line this host owes (a spawn failed with Muse's admission conflict while no turn took the line: muse_slots),
    which stays owed until a turn on this host takes it."""
    slots = getattr(turn, "slots", None)
    owed = slots.take_notice() if slots is not None else None
    if owed and not await muse_say(rpc, turn, tid, owed):
        slots.notice = True
    stuck = slots.take_stuck() if slots is not None else None
    if stuck and await muse_say(rpc, turn, tid, stuck):
        slots.stuck_said()


class GrokAgents:
    """The sub-agents a Grok turn started that are running (models/RpcChildAgents.tla).

    Grok reports each on its parent's session as an _x.ai/session_notification whose update is subagent_spawned
    (its subagent_id, the child's session) or subagent_finished (fixtures/grok-1.0.88-task-*.json). An agent counts
    from its spawn until its finish; a finish Grok never reports leaves it counted until the turn ends, when the
    driver reaps the harness and every agent with it (Turn.run then reports zero). The agents of a sub-agent count
    too: a child's session joins the family when its spawn is read."""

    METHOD = "_x.ai/session_notification"

    def __init__(self, root):
        self.root = root
        self.family = {root}
        self.running = {}   # child session: the description Grok gave it at its spawn
        self.models = {}    # child session: the model Grok gave it at its spawn (/agents)
        self.efforts = {}   # child session: its worker type's effort (grok_account.worker_effort); Grok says none

        self.finished_wakes = set()  # root children whose completion was already collected on this host
        self.wake_count = 0
        self.wake_previews = []

    def update(self, method, params, *, idle=False):
        """Takes one notification from the harness; returns the number of agents running."""
        session = params.get("sessionId")
        update = params.get("update") if method == self.METHOD and isinstance(session, str) and session in self.family else None
        kind = update.get("sessionUpdate") if isinstance(update, dict) else None
        child = update.get("subagent_id") if isinstance(update, dict) else None
        if isinstance(child, str) and child != self.root:
            if kind == "subagent_spawned":
                self.family.add(child)
                said = update.get("description")
                self.running[child] = said if isinstance(said, str) else ""
                model = update.get("model")
                self.models[child] = model if isinstance(model, str) else ""
                from .grok_account import worker_effort
                self.efforts[child] = worker_effort(update.get("subagent_type")) or ""
            elif kind == "subagent_finished":
                self.running.pop(child, None)
                self.models.pop(child, None)
                self.efforts.pop(child, None)
                will_wake = update.get("will_wake")
                if (session == self.root and (will_wake is True or (idle and will_wake is None))
                        and child not in self.finished_wakes):
                    self.finished_wakes.add(child)
                    self.wake_count += 1
                    if len(self.wake_previews) < WAKE["maxLines"]:
                        result = update.get("output") or update.get("error") or update.get("status") or "no result text"
                        self.wake_previews.append(f"{child}: {result}"[:WAKE["maxChars"] + 1])
        return len(self.running)

    def take_wake(self):
        """Take the pending summaries at a queue transition. Replay suppression lasts for the host."""
        prompt = woke(self.wake_previews, count=self.wake_count)
        self.wake_count = 0
        self.wake_previews.clear()
        return prompt

    def labels(self):
        """What each running sub-agent works on: the description Grok reported at its spawn; "" where none."""
        return list(self.running.values())

    def runs(self):
        """Each running sub-agent's (model, effort): the model Grok reported at its spawn, and the effort of the worker
        type it was spawned as (nexus-worker: medium; nexus-worker-<effort>), "" for another type."""
        return [(self.models.get(child, ""), self.efforts.get(child, "")) for child in self.running]


_INACTIVE_SUBAGENT_STATES = frozenset({
    "idle", "stopped", "killed", "completed", "done", "failed", "terminated", "exited", "cancelled", "canceled",
})


def _antigravity_tool_output(update):
    """Return (raw_output_obj, text_or_None) from an ACP tool_call / tool_call_update."""
    raw_out = update.get("rawOutput")
    parts = []
    if isinstance(raw_out, str):
        parts.append(raw_out)
    content = update.get("content")
    if isinstance(content, str):
        parts.append(content)
    elif isinstance(content, dict):
        inner = content.get("content") if isinstance(content.get("content"), dict) else content
        if isinstance(inner, dict) and isinstance(inner.get("text"), str):
            parts.append(inner["text"])
    elif isinstance(content, list):
        for item in content:
            if isinstance(item, str):
                parts.append(item)
            elif isinstance(item, dict):
                inner = item.get("content") if isinstance(item.get("content"), dict) else item
                if isinstance(inner, dict) and isinstance(inner.get("text"), str):
                    parts.append(inner["text"])
    if not parts and isinstance(raw_out, (dict, list)):
        return raw_out, json.dumps(raw_out)
    if not parts:
        return raw_out, None
    text = parts[0] if len(set(parts)) == 1 else "\n".join(parts)
    return raw_out, text


def _parse_invoked_conversation_id(raw_out, text):
    """Extract the spawned sub-agent's conversationId from invoke_subagent's output, or None."""
    if isinstance(raw_out, dict):
        cid = raw_out.get("conversationId")
        if isinstance(cid, str) and cid.strip():
            return cid.strip()
    if isinstance(text, str):
        brace = text.find("{")
        if brace >= 0:
            try:
                obj, _ = json.JSONDecoder().raw_decode(text[brace:])
                if isinstance(obj, dict) and isinstance(obj.get("conversationId"), str) and obj["conversationId"].strip():
                    return obj["conversationId"].strip()
            except ValueError:
                pass
        match = re.search(r'"conversationId"\s*:\s*"([^"]+)"', text)
        if match and match.group(1).strip():
            return match.group(1).strip()
    return None


def _parse_managed_subagent_list(raw_out, text):
    """Parse manage_subagents(Action='list') output into a list of sub-agent dicts, or None if no output is present."""
    if isinstance(raw_out, list):
        return [r for r in raw_out if isinstance(r, dict)]
    if isinstance(raw_out, dict) and isinstance(raw_out.get("subagents"), list):
        return [r for r in raw_out["subagents"] if isinstance(r, dict)]
    if not isinstance(text, str) or not text.strip():
        return None
    bracket = text.find("[")
    if bracket >= 0:
        try:
            arr, _ = json.JSONDecoder().raw_decode(text[bracket:])
            if isinstance(arr, list):
                return [r for r in arr if isinstance(r, dict)]
        except ValueError:
            pass
    if re.search(r"\b0\s+active\b|\bno\s+active\s+(?:direct\s+)?subagents?\b", text, re.I):
        return []
    return None


_KNOWN_EFFORT_SUFFIXES = ("none", "minimal", "low", "medium", "high", "xhigh", "max", "ultra")
_SUBAGENT_CID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,127}\Z")
_MAX_CHILD_TRANSCRIPT_SCAN = 32768


def _split_antigravity_model_id(value, offered=()):
    """Split an Antigravity runtime or config model string (e.g. 'gemini-4-hydrogen-tiered-high' or
    'gemini-4-carbon-high') into (catalog_model_id, effort)."""
    if not isinstance(value, str):
        return "", ""
    raw = value.strip()
    if not raw:
        return "", ""
    offered_set = set(offered) if offered else set()
    if raw in offered_set:
        return raw, ""
    for suffix in _KNOWN_EFFORT_SUFFIXES:
        tail = "-" + suffix
        if raw.endswith(tail) and len(raw) > len(tail):
            stem = raw[:-len(tail)]
            if stem.endswith("-tiered") and len(stem) > len("-tiered"):
                stem = stem[:-len("-tiered")]
            return stem, suffix
    if raw.endswith("-tiered") and len(raw) > len("-tiered"):
        return raw[:-len("-tiered")], ""
    return raw, ""


def _read_antigravity_transcript_run(brain_dir, cid, offered=()):
    """Read (model, effort) from `<brain_dir>/<cid>/.system_generated/logs/transcript.jsonl` via O_NOFOLLOW, or None."""
    if brain_dir is None or not isinstance(cid, str) or not _SUBAGENT_CID_RE.match(cid):
        return None
    from .account_runtime import DIRECTORY
    uid = os.getuid()
    fd = None
    try:
        fd = os.open(brain_dir, DIRECTORY)
        info = os.fstat(fd)
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != uid:
            return None
        for part in (cid, ".system_generated", "logs"):
            nxt = os.open(part, DIRECTORY, dir_fd=fd)
            os.close(fd)
            fd = nxt
            info = os.fstat(fd)
            if not stat.S_ISDIR(info.st_mode) or info.st_uid != uid:
                return None
        file_fd = os.open("transcript.jsonl", os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=fd)
        try:
            finfo = os.fstat(file_fd)
            if not stat.S_ISREG(finfo.st_mode) or finfo.st_uid != uid or finfo.st_size <= 0:
                return None
            raw = os.read(file_fd, _MAX_CHILD_TRANSCRIPT_SCAN)
        finally:
            os.close(file_fd)
    except OSError:
        return None
    finally:
        if fd is not None:
            try:
                os.close(fd)
            except OSError:
                pass
    text = raw.decode("utf-8", errors="replace")
    for line in text.splitlines():
        if '"model"' not in line:
            continue
        try:
            obj = json.loads(line)
        except ValueError:
            continue
        if isinstance(obj, dict) and isinstance(obj.get("model"), str) and obj["model"].strip():
            parsed = _split_antigravity_model_id(obj["model"], offered)
            if parsed[0]:
                return parsed
    return None


# A sub-agent that shows no step for this long is shown stalled, not live (server_limits child_stall_ms, which the
# server gives every driver as NEXUS_CHILD_STALL_MS; docs/policy.md): agy can report a sub-agent running and thinking
# while it does nothing (Emma, 2026-12-08: a child revived after a 401 sat "running, thinking" with its lastStepTime
# frozen for 17 minutes and counted as a live pip until killed by hand). Never ended for it: only shown.
CHILD_STALL_VARIABLE = "NEXUS_CHILD_STALL_MS"
CHILD_STALL_DEFAULT_MS = 900_000
# The clock a stall is measured on: the event loop's own in the driver (asyncio's loop.time() is time.monotonic), a
# walk's or a test's where they set it.
monotonic = time.monotonic
_CHILD_TOOL_ENDS = frozenset({"completed", "failed", "cancelled", "canceled"})


def child_stall_seconds(environ=None):
    """server_limits child_stall_ms as the driver was started with it, in seconds; the default when absent or unreadable
    (60000 to 86400000 ms, as the server bounds it)."""
    value = (os.environ if environ is None else environ).get(CHILD_STALL_VARIABLE, "")
    if value.isdigit() and 60_000 <= int(value) <= 86_400_000:
        return int(value) / 1000
    return CHILD_STALL_DEFAULT_MS / 1000


def _transcript_size(brain_dir, cid):
    """The size of a sub-agent's transcript.jsonl (its steps), reached as _read_antigravity_transcript_run reaches it;
    None when it cannot be read."""
    if brain_dir is None or not isinstance(cid, str) or not _SUBAGENT_CID_RE.match(cid):
        return None
    from .account_runtime import DIRECTORY
    fd = None
    try:
        fd = os.open(brain_dir, DIRECTORY)
        for part in (cid, ".system_generated", "logs"):
            nxt = os.open(part, DIRECTORY, dir_fd=fd)
            os.close(fd)
            fd = nxt
        info = os.stat("transcript.jsonl", dir_fd=fd, follow_symlinks=False)
        return info.st_size if stat.S_ISREG(info.st_mode) and info.st_uid == os.getuid() else None
    except OSError:
        return None
    finally:
        if fd is not None:
            try:
                os.close(fd)
            except OSError:
                pass


class AntigravityAgents:
    """The sub-agents an Antigravity turn started that are running (models/RpcChildAgents.tla).

    Antigravity reports invoke_subagent, send_message, and manage_subagents on the parent's session with session/update
    tool_call and tool_call_update:
    - A completed invoke_subagent binds the returned conversationId (falling back to toolCallId when absent in legacy
      1.5.16 updates) to rawInput.Role in running and roles, and resolves its (model, effort) from rawInput.Model /
      TypeName against the session's model, effort and catalog (confirming from the child's transcript.jsonl once its
      first model step writes one); a failed one made none.
    - A completed manage_subagents(Action="kill", ConversationIds=[...]) removes those conversationIds from running,
      roles, and models; Action="kill_all" clears all; Action="list" reconciles running against the reported live roster
      (retaining roles and models for idle sub-agents while counting only active/running ones).
    - A completed send_message(Recipient=<id>) to a known idle sub-agent marks it running again with its bound Role,
      model, and effort.
    - A running sub-agent that shows no step for child_stall_seconds (no completed invoke_subagent or send_message to
      it, no tool call of its own, and its transcript.jsonl not grown) is stalled once check_stalls() runs (the
      driver's timer, Turn._stall_check): still running here, but not live in the count (stalled_count) and labelled
      stalled; a step of its brings it back (models/RpcChildAgents.tla Stall, Step)."""

    def __init__(self, root, *, model="", effort="", offered=(), efforts=None, default_efforts=None, brain_dir=None,
                 stall_seconds=None, clock=None):
        self.root = root
        self.stall_seconds = child_stall_seconds() if stall_seconds is None else stall_seconds
        self.clock = clock          # the time now, seconds; None: monotonic, read at each call
        self.progress = {}          # conversationId: when it last showed a step
        self.sizes = {}             # conversationId: its transcript's size when last looked at
        self.calls = {}             # conversationId: its own tool calls in flight
        self.stalled = set()        # running conversationIds shown stalled
        self.running = {}       # conversationId (or toolCallId fallback): Role label of each running sub-agent
        self.roles = {}         # conversationId (or toolCallId fallback): Role label of each live (running or idle) sub-agent
        self.models = {}        # conversationId (or toolCallId fallback): (model, effort) of each live sub-agent
        self.verified = set()   # conversationIds whose (model, effort) was confirmed from transcript/list metadata
        self.call_to_cid = {}   # invoke_subagent toolCallId: bound conversationId
        self.invoked = {}       # toolCallId: (Role, Model, TypeName) for invoke_subagent calls not yet ended
        self.managing = {}      # toolCallId: (Action, tuple of ConversationIds) for manage_subagents calls
        self.messaged = {}      # toolCallId: Recipient conversationId for send_message calls
        self.parent_model = model if isinstance(model, str) else ""
        self.parent_effort = effort if isinstance(effort, str) else ""
        self.offered = list(offered) if offered else []
        self.efforts = {k: list(v) for k, v in efforts.items()} if isinstance(efforts, dict) else {}
        self.default_efforts = dict(default_efforts) if isinstance(default_efforts, dict) else {}
        self.brain_dir = Path(brain_dir) if brain_dir is not None else None

    def set_parent(self, model="", effort="", *, offered=None, efforts=None, default_efforts=None):
        if isinstance(model, str):
            self.parent_model = model
        if isinstance(effort, str):
            self.parent_effort = effort
        if offered is not None:
            self.offered = list(offered)
        if isinstance(efforts, dict):
            self.efforts = {k: list(v) for k, v in efforts.items()}
        if isinstance(default_efforts, dict):
            self.default_efforts = dict(default_efforts)

    def _default_effort_for(self, model):
        if not model:
            return ""
        levels = self.efforts.get(model)
        if levels == []:
            return ""
        default = self.default_efforts.get(model, "")
        if default and (not levels or default in levels):
            return default
        if levels:
            return "high" if "high" in levels else levels[0]
        if model.startswith(("gemini-4-", "claude-")) and "orchestrator" not in model:
            return "high"
        return ""

    def _effective_parent_effort(self):
        return self.parent_effort or self._default_effort_for(self.parent_model)

    def _tier_model(self, spec):
        # A guess until the child's transcript names its model (_refresh_transcript_run): Google resolves the tiers. On
        # 2026-12-18 pro ran gemini-helium-tiered-xhigh and flash gemini-4-hydrogen-tiered-high (Emma's children).
        if spec == "pro":
            if not self.offered or "gemini-helium" in self.offered:
                return "gemini-helium"
            for candidate in self.offered:
                if "helium" in candidate:
                    return candidate
        if not self.offered or "gemini-4-hydrogen" in self.offered:
            return "gemini-4-hydrogen"
        for candidate in self.offered:
            if "hydrogen" in candidate:
                return candidate
        if spec == "flash_lite":
            for candidate in self.offered:
                if "flash-lite" in candidate or "flash_lite" in candidate:
                    return candidate
        if spec in ("flash_lite", "flash"):
            for candidate in self.offered:
                if "flash" in candidate:
                    return candidate
        if spec == "pro":
            return self.offered[0]
        return "gemini-4-hydrogen"

    def _tier_effort(self, model, spec):
        levels = self.efforts.get(model)
        if levels == []:
            return ""
        preferred = ("low" if spec == "flash_lite"
                     else "xhigh" if spec == "pro" and ("helium" in model or "hydrogen" in model)
                     and (not levels or "xhigh" in levels)
                     else "high")
        if levels:
            if preferred in levels:
                return preferred
            default = self.default_efforts.get(model, "")
            if default in levels:
                return default
            return "high" if "high" in levels else levels[-1]
        return preferred

    def _resolve_spawn(self, req_model, type_name):
        spec = req_model.strip() if isinstance(req_model, str) else ""
        tname = type_name.strip() if isinstance(type_name, str) else ""
        if not spec:
            spec = "flash" if tname.lower() == "browser" else "inherit"
        if spec == "inherit":
            return (self.parent_model, self._effective_parent_effort())
        if spec in ("flash_lite", "flash", "pro"):
            model = self._tier_model(spec)
            return (model, self._tier_effort(model, spec))
        base, suffix_effort = _split_antigravity_model_id(spec, self.offered)
        if suffix_effort:
            return (base, suffix_effort)
        levels = self.efforts.get(base)
        if levels == []:
            return (base, "")
        if base == self.parent_model and self.parent_effort:
            return (base, self.parent_effort)
        if self.default_efforts.get(base):
            return (base, self.default_efforts[base])
        if self.parent_effort and (not levels or self.parent_effort in levels):
            return (base, self.parent_effort)
        return (base, self._default_effort_for(base))

    def _refresh_transcript_run(self, cid):
        if cid in self.verified or self.brain_dir is None:
            return False
        parsed = _read_antigravity_transcript_run(self.brain_dir, cid, self.offered)
        if parsed is None:
            return False
        t_model, t_effort = parsed
        prev_model, prev_effort = self.models.get(cid, ("", ""))
        effort = t_effort or ("" if self.efforts.get(t_model) == [] else (prev_effort or self._default_effort_for(t_model)))
        self.models[cid] = (t_model, effort)
        self.verified.add(cid)
        return True

    def _apply_manage(self, action, ids, update):
        if action == "kill_all":
            self.running.clear()
            self.roles.clear()
            self.models.clear()
            self.verified.clear()
        elif action == "kill":
            for cid in ids:
                self.running.pop(cid, None)
                self.roles.pop(cid, None)
                self.models.pop(cid, None)
                self.verified.discard(cid)
        elif action == "list":
            rows = _parse_managed_subagent_list(*_antigravity_tool_output(update))
            if rows is None:
                return
            active = {}
            live_ids = set()
            for row in rows:
                cid = row.get("conversationId") or row.get("id")
                if not isinstance(cid, str) or not cid.strip():
                    continue
                cid = cid.strip()
                live_ids.add(cid)
                role = row.get("role") if isinstance(row.get("role"), str) else row.get("Role")
                if isinstance(role, str) and role:
                    self.roles[cid] = role
                elif cid not in self.roles:
                    self.roles[cid] = ""
                rep_model = row.get("model") if isinstance(row.get("model"), str) else row.get("modelId")
                rep_effort = (row.get("effort") if isinstance(row.get("effort"), str)
                              else row.get("thinkingLevel") if isinstance(row.get("thinkingLevel"), str)
                              else row.get("reasoningEffort"))
                if (isinstance(rep_model, str) and rep_model.strip()) or (isinstance(rep_effort, str) and rep_effort.strip()):
                    base, suffix_eff = _split_antigravity_model_id(rep_model or "", self.offered)
                    prev_m, prev_e = self.models.get(cid, (self.parent_model, self._effective_parent_effort()))
                    new_m = base or prev_m
                    new_e = (rep_effort.strip() if isinstance(rep_effort, str) and rep_effort.strip()
                             else suffix_eff or (prev_e if new_m == prev_m else self._default_effort_for(new_m)))
                    self.models[cid] = (new_m, new_e)
                    self.verified.add(cid)
                elif cid not in self.models:
                    if not self._refresh_transcript_run(cid):
                        self.models[cid] = (self.parent_model, self._effective_parent_effort())
                state = row.get("state") or row.get("status")
                if isinstance(state, str) and state.strip().lower() in _INACTIVE_SUBAGENT_STATES:
                    continue
                self._refresh_transcript_run(cid)
                active[cid] = self.roles.get(cid, "")
            self.roles = {cid: r for cid, r in self.roles.items() if cid in live_ids}
            self.models = {cid: m for cid, m in self.models.items() if cid in live_ids}
            self.verified.intersection_update(live_ids)
            for cid in active:
                if cid not in self.running:
                    self._stepped(cid)      # newly active: a send_message the driver did not see, or a new start
            self.running = active

    def now(self):
        return (self.clock or monotonic)()

    def _stepped(self, cid):
        """Sub-agent `cid` showed a step: live, measured from now."""
        self.progress[cid] = self.now()
        self.stalled.discard(cid)

    def _prune(self):
        for book in (self.progress, self.sizes, self.calls):
            for cid in [c for c in book if c not in self.running]:
                del book[cid]
        self.stalled &= self.running.keys()

    def check_stalls(self):
        """Marks stalled each running sub-agent with no tool call in flight that has shown no step for stall_seconds;
        one whose transcript grew since it was last looked at stepped, a stalled one too (and is live again). A stalled
        one is looked at again each stall_seconds. Returns whether any changed."""
        now, changed = self.now(), False
        for cid in list(self.running):
            if self.calls.get(cid):
                continue
            since = self.progress.setdefault(cid, now)
            if now - since < self.stall_seconds:
                continue
            if cid in self.stalled:
                self.progress[cid] = now    # looked at now: again in stall_seconds
            size = _transcript_size(self.brain_dir, cid)
            if size is not None and size != self.sizes.get(cid):
                self.sizes[cid] = size
                changed = changed or cid in self.stalled
                self._stepped(cid)
                continue
            if cid not in self.stalled:
                self.stalled.add(cid)
                self.progress[cid] = now
                changed = True
        return changed

    def next_stall_at(self):
        """When the timer next looks (this clock): the next running sub-agent that would be stalled with no step
        meanwhile, or the next look at a stalled one's transcript; None when none runs with no tool call in flight."""
        due = [self.progress.get(cid, self.now()) + self.stall_seconds for cid in self.running
               if not self.calls.get(cid)]
        return min(due) if due else None

    def stalled_count(self):
        return len(self.stalled & self.running.keys())

    def update(self, method, params):
        """Takes one notification from the harness; returns the number of agents running. A call is known by what its
        first report said: an update may carry only its toolCallId and status (ACP's tool_call_update sends what
        changed), so the name and input of its tool_call stand for it."""
        update = params.get("update") if method == "session/update" and params.get("sessionId") == self.root else None
        if not isinstance(update, dict):
            return len(self.running)
        su = update.get("sessionUpdate")
        if su not in ("tool_call", "tool_call_update"):
            if self.brain_dir is not None and su in ("usage_update", "agent_thought_chunk", "agent_message_chunk"):
                for cid in list(self.running):
                    self._refresh_transcript_run(cid)
            return len(self.running)
        key, name, raw = update.get("toolCallId"), update.get("name"), update.get("rawInput")
        if not isinstance(key, str):
            return len(self.running)
        if ":" in key:
            sub_cid = key.split(":", 1)[0]
            if sub_cid in self.running:
                # A tool call of the sub-agent's own is a step; while one is in flight it is never stalled.
                calls = self.calls.setdefault(sub_cid, set())
                (calls.discard if update.get("status") in _CHILD_TOOL_ENDS else calls.add)(key)
                self._stepped(sub_cid)
                if self.brain_dir is not None:
                    self._refresh_transcript_run(sub_cid)
        inp = raw if isinstance(raw, dict) else update.get("args") if isinstance(update.get("args"), dict) else None
        if name == "invoke_subagent":
            prev_role, prev_model, prev_type = self.invoked.get(key, ("", "", ""))
            role = inp.get("Role", inp.get("role")) if isinstance(inp, dict) else None
            req_model = inp.get("Model", inp.get("model")) if isinstance(inp, dict) else None
            type_name = inp.get("TypeName", inp.get("typeName")) if isinstance(inp, dict) else None
            self.invoked[key] = (
                role if isinstance(role, str) and role else prev_role,
                req_model if isinstance(req_model, str) and req_model else prev_model,
                type_name if isinstance(type_name, str) and type_name else prev_type,
            )
        elif name == "manage_subagents":
            prev_action, prev_ids = self.managing.get(key, (None, ()))
            action = inp.get("Action", inp.get("action")) if isinstance(inp, dict) else None
            raw_ids = inp.get("ConversationIds", inp.get("conversationIds")) if isinstance(inp, dict) else None
            ids = (tuple(c.strip() for c in raw_ids if isinstance(c, str) and c.strip())
                   if isinstance(raw_ids, list) else prev_ids)
            self.managing[key] = (action if isinstance(action, str) else prev_action, ids)
        elif name == "send_message":
            recipient = inp.get("Recipient", inp.get("recipient")) if isinstance(inp, dict) else None
            if isinstance(recipient, str) and recipient.strip():
                self.messaged[key] = recipient.strip()
        status = update.get("status")
        if key in self.invoked and status == "completed":
            role, req_model, type_name = self.invoked.pop(key)
            parsed_cid = _parse_invoked_conversation_id(*_antigravity_tool_output(update))
            cid = parsed_cid or self.call_to_cid.get(key) or key
            self.call_to_cid[key] = cid
            if not role and cid in self.roles:
                role = self.roles[cid]
            self.roles[cid] = role
            self.running[cid] = role
            self._stepped(cid)
            if req_model or type_name or cid not in self.models:
                self.models[cid] = self._resolve_spawn(req_model, type_name)
                self.verified.discard(cid)
            self._refresh_transcript_run(cid)
        elif key in self.invoked and status == "failed":
            del self.invoked[key]
        elif key in self.managing and status in ("completed", "failed"):
            action, ids = self.managing.pop(key)
            if status == "completed":
                self._apply_manage(action, ids, update)
        elif key in self.messaged and status in ("completed", "failed"):
            recipient = self.messaged.pop(key)
            if status == "completed":
                role = self.roles.setdefault(recipient, "")
                self.running[recipient] = role
                self._stepped(recipient)
                if recipient not in self.models and not self._refresh_transcript_run(recipient):
                    self.models[recipient] = (self.parent_model, self._effective_parent_effort())
        self._prune()
        return len(self.running)

    def _order(self):
        """The running sub-agents, live first, then the stalled: the count the driver writes leaves the stalled out."""
        return ([cid for cid in self.running if cid not in self.stalled]
                + [cid for cid in self.running if cid in self.stalled])

    def labels(self):
        """What each sub-agent works on: the Role invoke_subagent gave it; "" where none. Live ones first."""
        return [self.running[cid] for cid in self._order()]

    def stalled_labels(self):
        """The Roles of the stalled sub-agents, for nexus_health."""
        return [self.running[cid] for cid in self._order() if cid in self.stalled]

    def runs(self):
        """Each running sub-agent's (model, effort), in the order of labels()."""
        return [self.models.get(cid, ("", "")) for cid in self._order()]

    def park(self):
        """End of a turn on a parked host: no sub-agent runs now, while live idle sub-agents keep their Role, model and
        effort for send_message / manage_subagents on later turns of the same host."""
        self.running.clear()
        self.invoked.clear()
        self.managing.clear()
        self.messaged.clear()
        self._prune()


async def codex(rpc, turn):
    captured = generation()
    # sessionMcp: Muse refuses a session/start carrying config.mcpServers (the served tools) without it.
    await rpc.call("initialize", {
        "clientInfo": {"name": "nexus", "version": "1"},
        "capabilities": {"experimentalApi": True, "requestedCapabilities": ["sessionMcp"]},
    })
    await rpc.notify("initialized", {})
    auth = (await rpc.call("account/read", {"refreshToken": False}))["account"]
    if auth is None or auth.get("type") == "apiKey":
        raise Failure("Codex requires a ChatGPT subscription login.", "no-credential", revoked=True)
    if auth.get("type") != "chatgpt":
        raise Failure("Codex did not confirm a ChatGPT account.")
    from .codex_account import matches_personal, personal_email
    expected = personal_email(turn.account)
    if expected and not matches_personal(expected, auth.get("email"), auth.get("planType")):
        raise Failure("Sign in to the Personal workspace for the selected ChatGPT email.", "no-credential", revoked=True)
    turn.credential(subscription("codex", auth.get("planType")))
    first = await refresh_choices(rpc, "codex", turn.account, captured)
    turn.model = turn.model or first
    # Older app servers can decline the optional quota method. They can still serve the turn.
    snapshot = await rpc.call("account/rateLimits/read", {}, optional=True)
    if isinstance(snapshot, dict):
        codex_quota(turn, snapshot.get("rateLimits"))
    cwd = str(Path(turn.cwd).resolve(strict=True))
    options = {
        "cwd": cwd,
        "runtimeWorkspaceRoots": [cwd],
        "developerInstructions": turn.instructions,
        "modelProvider": "openai",
        "approvalPolicy": "never",
        "permissions": turn.provider.PROFILE,
    }
    if turn.model:
        options["model"] = turn.model
    result = await session(
        rpc.call,
        ("thread/start", options),
        # excludeTurns: the driver reads nothing of the thread's history, and Codex 0.167 otherwise sends all of it in
        # this one response line, which grows with every turn (Stella's thread passed 4 MiB on 2026-11-30, and each
        # resume of it then failed until the session was cleared).
        ("thread/resume", {**options, "threadId": turn.resume, "excludeTurns": True}),
        turn.resume,
        turn.missing,
    )
    if (
        (result.get("activePermissionProfile") or {}).get("id") != turn.provider.PROFILE
        or result.get("approvalPolicy") != "never"
        or result.get("cwd") != options["cwd"]
        or result.get("runtimeWorkspaceRoots") != options["runtimeWorkspaceRoots"]
    ):
        raise Failure("Codex did not confirm the named permission profile and workspace.", "other")
    sid = turn.session(result["thread"]["id"])
    names = getattr(turn, "names", None)
    if names is not None:
        names.thread(result["thread"])
    turn.sid = sid
    turn.session_model = turn.model
    turn.agents = CodexAgents(sid)
    from .driver import emit
    rpc.goal = turn.codex_goal = CodexGoal(sid, emit)
    snapshot = await rpc.call("thread/goal/get", {"threadId": sid}, optional=True)
    if isinstance(snapshot, dict) and "goal" in snapshot:
        turn.codex_goal.answer("thread/goal/get", snapshot, 0)
    await codex_prompt(rpc, turn)


async def codex_prompt(rpc, turn):
    """One nexus turn on a Codex app server that is up. Codex begins no turn of its own when sub-agents end
    (fixtures/codex-0.167.2-subagent-after-turn.json), and its model sees their results only through wait_agent, so
    the results codex_idle gathered go to the AI in full ahead of the prompt; a wake's turn has them alone. An agent
    that ends during the turn has its result gathered too (codex_gather), and held for a wake after the turn unless the
    AI waits for it: a wait_agent call that completes takes what was gathered before it, the agents' final answers in
    its mailbox (fixtures/codex-0.167.2-subagent-interrupt-wait.json); models/RpcWake.tla, Finish and Taken."""
    sid = turn.sid
    request = goal_request(turn.prompt, sid) if turn.goal_prompt else None
    if request is not None:
        method, params = request
        try:
            revision = turn.codex_goal.revision
            turn.codex_goal.answer(method, await rpc.call(method, params), revision)
        except Failure as exc:
            turn.codex_goal.report("goal", state="refused", cause=str(exc))
            turn.goal_prompt = False
            return
        turn.goal_prompt = False
        tid = await codex_goal_turn_id(rpc, turn, check=method == "thread/goal/set")
        if tid:
            await codex_turn(rpc, turn, tid)
        return
    tid = await codex_goal_turn_id(rpc, turn, check=False)
    if tid and turn.wake and not turn.results:
        await codex_turn(rpc, turn, tid)
        return
    prompt, images = with_images(turn, True)
    results, turn.results = turn.results, {}
    if results:
        given = "\n\n".join(WAKE["codexResult"].format(path=path) + "\n" + text_ for path, text_ in results.items())
        prompt = (WAKE["codexIntro"] + "\n\n"
                  + sentence_cut(given, 65536)
                  + ("" if turn.wake else "\n\n---\n\n" + prompt))
    opts = {"threadId": sid, "input": [text(prompt)] + [
        {"type": "image", "url": f"data:{kind};base64,{base64.b64encode(data).decode('ascii')}"} for _, kind, data in images]}
    # A resumed or kept thread may already have started autonomous work. Steer an observed turn;
    # if none was observed, turn/start accepts this input once even when a native start races it.
    # Codex selects the settings for its autonomous turns. turn/steer has no model or effort fields;
    # preserve the selection until Nexus can send it on the next turn/start below.
    if tid:
        try:
            await rpc.call("turn/steer", {"threadId": sid, "expectedTurnId": tid, "input": opts["input"]})
        except Failure as exc:
            if exc.code != "turn-ended":
                raise
            # The old turn did not take the input. turn/start atomically enters the replacement if one
            # has begun, or starts an ordinary turn. Its returned ID is authoritative for this input.
        else:
            await codex_turn(rpc, turn, tid)
            return
    if turn.model and turn.model != turn.session_model:
        # A model chosen since the host started: Codex runs this turn and those after it on it.
        opts["model"] = turn.model
    if turn.effort:
        opts["effort"] = turn.effort
    may_join_native = turn.codex_goal.active or tid is not None
    result = await rpc.call("turn/start", opts, quota_provider=turn.harness)
    tid = result["turn"]["id"]
    # A raced start can join Codex's existing turn. Repeat a model selection at the next explicit start
    # if this reply did not establish that the requested model was installed on a fresh turn.
    turn.session_model = None if may_join_native and "model" in opts else turn.model
    await codex_turn(rpc, turn, tid)


async def codex_goal_turn_id(rpc, turn, *, check):
    """Take a native start already observed, or ask once if an active goal has a running turn."""
    if turn.adopt is not None:
        tid, turn.adopt = turn.adopt, None
        return tid
    def buffered_start():
        return next((tid for method, params in rpc.events if (tid := codex_started(turn, method, params))), None)

    tid = buffered_start()  # codex_turn consumes the buffered notifications in order
    if tid or not check or not turn.codex_goal.active:
        return tid
    # A confirmed set may start work before or after its reply. Query once for its latest ID.
    # If it starts later, codex_idle adopts it; an active goal alone never promises another turn.
    page = await rpc.call("thread/turns/list", {
        "threadId": turn.sid, "limit": 1, "sortDirection": "desc", "itemsView": "notLoaded",
    }, optional=True)
    rows = page["data"] if page is not None else []
    tid = buffered_start()
    if tid or not rows:
        return tid
    return rows[0]["id"] if rows[0]["status"] == "inProgress" else None


async def codex_turn(rpc, turn, tid):
    sid = turn.sid
    rpc.interrupt = {"id": -1, "method": "turn/interrupt", "params": {"threadId": sid, "turnId": tid}}
    def codex_input(said):
        body, imgs = with_images(turn, True, prompt=said)
        return [text(body)] + [
            {"type": "image", "url": f"data:{kind};base64,{base64.b64encode(data).decode('ascii')}"}
            for _, kind, data in imgs
        ]

    # Messages the server writes into the turn go to Codex as they come (fixtures/codex-0.167.2-steer-wait.json).
    await turn.steering(rpc, "turn/steer",
                        lambda said: {"threadId": sid, "expectedTurnId": tid, "input": codex_input(said)})
    failure_notice = None
    last = None     # the last event of this thread before the turn's end, said when the turn does not complete
    images = CodexTurnImages(turn)
    while True:
        method, params = await rpc.event()
        codex_background(turn, method, params)
        if params.get("threadId") != sid:
            continue
        if method != "turn/completed":
            last = codex_event_name(method, params)
        if method == "thread/tokenUsage/updated" and params.get("turnId") == tid:
            codex_usage(turn, params.get("tokenUsage"))
        codex_compaction(turn, method, params)
        if method == "item/completed" and params.get("turnId") == tid:
            item = params["item"]
            if item.get("type") == "agentMessage":
                turn.block(item["text"])
            elif item.get("type") == "imageGeneration":
                images.handle(item)
            elif item.get("type") == "collabAgentToolCall" and item.get("tool") == "wait":
                turn.results.clear()
        if method == "error" and params.get("turnId") == tid and params.get("willRetry") is False:
            failure_notice = params.get("error")
        if method == "turn/completed" and params["turn"]["id"] == tid:
            await turn.steered_end(rpc)
            # A turn Codex did not complete leaves its app server up: Turn.run keeps it, with its agents and programs,
            # when any runs (Failure.turn_only); any other failure reaps it, and its agents with it, and reports zero.
            completed = params["turn"]
            if completed["status"] == "failed":
                error = completed.get("error") or failure_notice
                if turn_quota("codex", error):
                    raise usage_limit()
                if turn_throttle("codex", error):
                    raise rate_limit("codex")
                # Terminal provider metadata only. Never copy arbitrary error bodies into the health readout.
                if isinstance(error, dict) and error.get("message") in (
                    "Fatal error: application network permission was revoked",
                    "application network permission was revoked",
                ):
                    raise Failure("Codex reported that application network permission was revoked.",
                                  fix="Check the provider's access for this account before continuing.")
            if completed["status"] != "completed":
                raise codex_incomplete(completed, failure_notice, last)
            for item in completed.get("items") or ():
                images.handle(item)
            return


# The cause of a Codex turn that did not complete, as the turn's own end gave it (Stella, 2026-12-18: 29 turns told
# only "Codex did not complete the turn", each OpenAI's cybersecurity check refusing it, codex_error_info cyber_policy
# in the rollout, the driver and Codex both exiting 0): the status, Codex's error code (codexErrorInfo, a name of
# Codex's protocol), its message (redacted and cut: a provider's own words, never a body of the transcript's) and the
# last event of the thread before the end. The first words stay "Codex did not complete the turn", which the server's
# message table reads (src/server/driver_messages.cpp harness_unresponsive).
INCOMPLETE_MESSAGE = 200
CYBER_POLICY_FIX = ("OpenAI's cybersecurity check refused the conversation, not nexus or the account. nexus recovers it "
                    "as any failed turn; the same context may be refused again until it changes: rephrase the request, "
                    "or start the conversation afresh if it keeps failing.")


def codex_error_code(error):
    """Codex's own name for a turn's error (codexErrorInfo, or codex_error_info as its rollout writes it): a string,
    or the one key of an object such as {"httpConnectionFailed": {...}}; None when it gave none."""
    if not isinstance(error, dict):
        return None
    info = error.get("codexErrorInfo", error.get("codex_error_info"))
    if isinstance(info, str) and info:
        return info[:64]
    if isinstance(info, dict) and info:
        return str(next(iter(info)))[:64]
    return None


def codex_cyber_policy(code):
    return isinstance(code, str) and code.replace("_", "").lower() == "cyberpolicy"


def codex_event_name(method, params):
    """An event as the cause names it: its method, and for an item, the item's type."""
    item = params.get("item")
    kind = item.get("type") if isinstance(item, dict) else None
    return f"{method} ({kind})" if isinstance(kind, str) and kind else method


def codex_incomplete(completed, notice, last):
    """The Failure for a turn/completed whose status is not completed: what Codex said of it, in one line."""
    from .driver import redacted
    status = completed.get("status")
    error = completed.get("error") or notice
    code = codex_error_code(error)
    message = error.get("message") if isinstance(error, dict) else error if isinstance(error, str) else None
    words = redacted(message)
    if len(words) > INCOMPLETE_MESSAGE:
        words = words[:INCOMPLETE_MESSAGE - 1] + "\u2026"
    parts = [f"status {status}" if isinstance(status, str) and status else "no status"]
    if codex_cyber_policy(code):
        parts.append(f"OpenAI's cybersecurity check refused it (Codex error {code})")
    elif code:
        parts.append(f"Codex error {code}")
    if words:
        parts.append(f'"{words}"')
    if status == "interrupted" and not error:
        parts.append("interrupted by Codex, not by nexus")
    parts.append(f"its last event before the end: {last}" if last else "no event of the turn came before its end")
    return Failure("Codex did not complete the turn: " + "; ".join(parts) + ".",
                   fix=CYBER_POLICY_FIX if codex_cyber_policy(code) else None, turn_only=True)


def codex_compaction(turn, method, params):
    """Codex compacting the AI's own context (its thread, not a sub-agent's), as the server's one green bubble
    (docs/compaction.md): a contextCompaction item's item/started begins it and its item/completed ends it, compacted.
    The item and the two notifications are Codex's app server protocol's own (`codex app-server generate-ts`, 0.153.4:
    ThreadItem {type: "contextCompaction", id}, ItemStartedNotification, ItemCompletedNotification); no recording of a
    live compaction exists yet. A compaction that fails ends with the turn (its error), never with item/completed: the
    server then clears the bubble and logs it. A completed one with no start seen is still one compaction."""
    item = params.get("item")
    if method not in ("item/started", "item/completed") or not isinstance(item, dict) or item.get("type") != "contextCompaction":
        return
    from .driver import emit
    if method == "item/started":
        if not getattr(turn, "compacting", False):
            turn.compacting = True
            emit("compaction", phase="start")
    else:
        turn.compacting = False
        emit("compaction", phase="end", ok=True)


def codex_gather(turn, agents, method, params):
    """Gathers each sub-agent's result from its own thread's turn/completed (its agentMessage items: Codex puts no text
    in the parent's subAgentActivity completed) into turn.results, by the agent's path."""
    thread, item = params.get("threadId"), params.get("item")
    if isinstance(item, dict) and item.get("type") == "subAgentActivity" and isinstance(item.get("agentThreadId"), str):
        turn.paths[item["agentThreadId"]] = item.get("agentPath") or item["agentThreadId"]
    completed = params.get("turn") if method == "turn/completed" else None
    if isinstance(completed, dict) and isinstance(thread, str) and thread != agents.root and thread in agents.family:
        said = [i.get("text") for i in completed.get("items") or [] if isinstance(i, dict)
                and i.get("type") == "agentMessage" and isinstance(i.get("text"), str)]
        turn.results[turn.paths.get(thread, thread)] = "\n".join(said) or f"no result text (status {completed.get('status')})"


def codex_background(turn, method, params):
    if method == "account/rateLimits/updated":
        codex_quota(turn, params.get("rateLimits"))
    else:
        codex_programs(turn, turn.agents, method, params)
        turn.child_agents(turn.agents.update(method, params))
        codex_gather(turn, turn.agents, method, params)


def codex_started(turn, method, params):
    if method == "turn/started" and params.get("threadId") == turn.sid:
        return params["turn"]["id"]
    return None


async def codex_idle(rpc, turn):
    """The app server between turns while sub-agents or programs outlive the last turn, or their results wait for the
    AI (driver.Turn.idle): reads it, counting each one's end and gathering its result (codex_gather). Once none runs
    and there are results, returns the wake's prompt; the results themselves go to the AI with the next turn
    (codex_prompt). models/RpcWake.tla, Wake."""
    while not (turn.children == 0 and turn.results):
        method, params = await rpc.event()
        tid = codex_started(turn, method, params)
        if tid:
            turn.adopt = tid
            return WAKE["codexGoal"]
        codex_background(turn, method, params)
    return woke([f"{path}: {result}" for path, result in turn.results.items()])


async def acp_efforts(rpc, sid, configs):
    """An ACP session lists the effort levels of its current model only, and Antigravity's differ by model (Gemini 4
    Neon has xhigh, Carbon stops at high, an orchestrator has none). Select each other model in turn, read the levels
    its reply lists, then select the session's own model again. Returns the levels by model, None when the session
    has no model choice, and the configOptions as the session last reported them."""
    model = acp_option(configs, "model")
    original = (model or {}).get("currentValue")
    if not isinstance((model or {}).get("id"), str) or not isinstance(original, str):
        return None, configs
    orig_eff = acp_option(configs, "effort") or {}
    efforts = {original: list(acp_values(orig_eff.get("options", [])))}
    defaults = ({original: orig_eff["currentValue"]}
                if isinstance(orig_eff.get("currentValue"), str) and orig_eff["currentValue"] else {})
    last = configs
    for value in list(acp_values(model.get("options", [])))[:32]:
        if value in efforts or not isinstance(value, str):
            continue
        reply = await rpc.call("session/set_config_option", {"sessionId": sid, "configId": model["id"], "value": value})
        last = reply.get("configOptions") if isinstance(reply, dict) else None
        if not isinstance(last, list):
            raise ValueError("The ACP session did not report its options after a model change.")
        eff_opt = acp_option(last, "effort") or {}
        efforts[value] = list(acp_values(eff_opt.get("options", [])))
        if isinstance(eff_opt.get("currentValue"), str) and eff_opt["currentValue"]:
            defaults[value] = eff_opt["currentValue"]
    if last is not configs:
        reply = await rpc.call("session/set_config_option", {"sessionId": sid, "configId": model["id"], "value": original})
        last = reply.get("configOptions") if isinstance(reply, dict) else None
        if not isinstance(last, list):
            raise ValueError("The ACP session did not report its options after a model change.")
    if rpc is not None:
        rpc._acp_default_efforts = defaults
    return efforts, last


async def account_efforts(rpc, sid, configs, home, *, captured, force=False, directory=None):
    """Reuse this account's successful discovery for a day; ACP reports the available models on session open."""
    model = acp_option(configs, "model") or {}
    offered = list(acp_values(model.get("options", [])))
    if not offered:
        return await acp_efforts(rpc, sid, configs)
    path = Path(home) / "nexus-model-efforts.json"
    current = model.get("currentValue")
    current_levels = list(acp_values((acp_option(configs, "effort") or {}).get("options", [])))

    def recent():
        try:
            data = json.loads(path.read_text())
            levels = data["levels"]
            if (current_catalog(data, captured) and data["offered"] == offered
                    and isinstance(levels, dict) and levels.get(current) == current_levels
                    and all(isinstance(group, list) and all(isinstance(v, str) for v in group)
                            for group in levels.values())):
                defaults = data.get("defaults")
                if rpc is not None and isinstance(defaults, dict):
                    rpc._acp_default_efforts = {k: v for k, v in defaults.items()
                                                if isinstance(k, str) and isinstance(v, str) and v}
                return levels
        except (OSError, ValueError, TypeError, KeyError):
            pass
        return None

    # A second session waiting on the same account can reuse the first session's completed check.
    async with account_lock(path.with_suffix(".lock")):
        cached = None if force else recent()
        if cached is not None:
            return cached, configs
        levels, restored = await acp_efforts(rpc, sid, configs)
        defaults = getattr(rpc, "_acp_default_efforts", None) if rpc is not None else None
        if levels is not None and captured is not None and captured == generation(directory):
            payload = {"checked": time.time(), "generation": captured, "format": CATALOG_FORMAT,
                       "offered": offered, "levels": levels}
            if isinstance(defaults, dict) and defaults:
                payload["defaults"] = defaults
            write_json(path, json.dumps(payload))
        return levels, restored


def served_methods(turn):
    """The tools the driver serves this turn (project_tools): the only ones a harness's approval request may run."""
    # The same list project_tools serves (listed_tools), so a tool it lists is never refused here: Grok ends the
    # whole turn over one refused call (nexus_github, nexus_ssh and nexus_sprint were, on Studio 2026-11-29).
    from . import project_tools
    project = getattr(turn, "project_enabled", False)
    get = lambda name: getattr(turn, name, None)
    return {tool["name"] for tool in project_tools.listed_tools(
        health=bool(get("project_socket")), shell=project, broker=project or get("harness") == "codex", toolkit_path=get("toolkit"), reserve=get("reserve"),
        fleet_config=get("fleet_config"), sprint=get("sprint"), vault=get("vault"), cairn=get("cairn"),
        roadmap=get("roadmap"), nova=get("nova"), sandbox=get("sandbox"), query_bus=get("bus_status"),
        native_send=get("native_bus"), sender=get("bus_sender"), ask_secret=secret_tool.served(turn),
        ledger=get("ledger_ask"),
        source=get("source"), house=get("house"), ui=get("ui"), version=get("version"), discord=get("discord"), bsky=get("bsky"), mail=get("mox_mail"),
        child_batch=get("harness") == "grok")}


def serve_project_methods(rpc, turn, sid):
    if getattr(turn, "project_socket", None):
        rpc.project_methods = served_methods(turn)
        rpc.project_session = sid


def acp_mcp(turn):
    """The command the harness starts for the turn's project tools: the one the driver chose at the host's start
    (Turn.mcp_spec: nexus-sandbox dial in a Linux wall), else nc on its socket; None with no project tools."""
    if not getattr(turn, "project_socket", None):
        return None
    return getattr(turn, "mcp_spec", None) or mcp_spec(turn.project_socket)


async def acp(rpc, turn):
    captured = generation()
    init = await rpc.call("initialize", {"protocolVersion": 1, "clientCapabilities": {}})
    # nc on the socket, or in a Linux wall nexus-sandbox dial (account_runtime.mcp_spec, dial.py); the params by the
    # constructor a Grok child worker's session takes too (account_runtime.acp_session_params, grok_batch).
    options = acp_session_params(turn.cwd, acp_mcp(turn))
    caps = init["agentCapabilities"]
    if turn.harness == "antigravity":
        if not caps.get("_meta", {}).get("antigravity", {}).get("systemPrompt", {}).get("append"):
            raise Failure("This Antigravity version cannot append AI instructions.")
        options["_meta"] = {"antigravity": {"systemPrompt": {"append": turn.instructions}}}
    else:
        methods = {m["id"] for m in init["authMethods"]}
        if "cached_token" in methods:
            await rpc.call("authenticate", {"methodId": "cached_token", "_meta": {"headless": True}})
        elif init.get("_meta", {}).get("defaultAuthMethodId") not in (None, "grok.com"):
            raise Failure("Grok did not confirm use of its cached Grok account login.")
        if not caps.get("promptCapabilities", {}).get("embeddedContext"):
            raise Failure("This Grok version cannot accept AI context.")
    # ACP load replays the conversation's whole history as notifications before its answer: drop each as it comes
    # rather than buffer it (a long conversation passed the buffer's 4096 and broke every turn, Johnny 2026-12-01).
    def capture_replay(method, params):
        if turn.harness == "grok" and method == "_x.ai/models/update":
            grok_models(turn, params)

    async def replaying(method, params):
        return await rpc.call(method, params, handle=capture_replay)

    owed, opened = owe_instructions(turn), []

    def began():
        opened.append(True)
        owed()

    observed_at = time.time()
    # Antigravity's room MCP configuration, its sub-agents' one source of the served tools, is written only once the
    # session is open: there as it opens, agy renames the session's own server nexus_project_<hash>, and the AI lists
    # the tools twice (antigravity_account.write_project_mcp). A kept room has the last host's, so it goes first.
    room_mcp = acp_mcp(turn) if turn.harness == "antigravity" else None
    agents = Path(turn.cwd) / ".agents"
    if room_mcp is not None:
        await asyncio.to_thread(antigravity_account.remove_project_mcp, agents)
    result = await session(
        replaying,
        ("session/new", options),
        ("session/load", {**options, "sessionId": turn.resume}),
        turn.resume,
        turn.missing,
        began,
    )
    if room_mcp is not None:
        await asyncio.to_thread(antigravity_account.write_project_mcp, agents,
                                json.dumps({"mcpServers": {"nexus_project": room_mcp}}))
    if turn.harness == "grok":
        grok_models(turn, result.get("models"))
    # Antigravity's catalog is written below, once each model's effort levels are known.
    try:
        if turn.harness != "antigravity":
            first = await session_catalog(turn.harness, turn.account, None, observed=acp_models(result) or {},
                                          captured=captured, observed_at=observed_at)
            turn.model = turn.model or first
    except (OSError, ValueError, KeyError, TypeError):
        logging.warning("%s did not provide a new model catalog", turn.harness)
    # ACP load can replay old transcript updates before the response.
    rpc.events.clear()
    if turn.harness == "antigravity":
        # agy's ACP reports its plan's tier here and nothing of its quota: its capabilities' `_meta.antigravity` names
        # only `systemPrompt` and `tier`, its `usage_update` is the context window (`used`, `size`) and a prompt's
        # `usage` its tokens (fixtures/antigravity-1.5.16-*.json; agy 1.5.20's acp packages name no quota field
        # either). Its per-model quota is read only by its own `/usage` and `/quota`, so /usage says Antigravity does
        # not report it (server/conversation.star).
        tier = result.get("_meta", {}).get("antigravity", {}).get("tier", {})
        turn.credential(subscription("antigravity", tier.get("name"), tier.get("id")))
        await antigravity_quota(turn)
    else:
        # Grok loads this account's subscription during session/new or session/load.
        billing = await rpc.call("_x.ai/billing", {})
        turn.credential(subscription("grok", billing.get("subscription_tier")))
        # The same answer carries the plan's included usage: no other call is made for it.
        grok_quota(turn, billing)
    sid = turn.session(result.get("sessionId") or turn.resume)
    serve_project_methods(rpc, turn, sid)
    configs = result.get("configOptions", [])
    known = True
    efforts = None
    default_efforts = None
    if turn.harness == "antigravity":
        try:
            efforts, configs = await account_efforts(rpc, sid, configs, turn.account_home, captured=captured)
            default_efforts = getattr(rpc, "_acp_default_efforts", None)
            # The first model listed is the catalog's default, as for the other harnesses.
            first = await session_catalog(
                turn.harness, turn.account, None,
                observed=acp_models(result, efforts, default_efforts) or {},
                captured=captured, observed_at=observed_at,
            )
            turn.model = turn.model or first
        except (Failure, OSError, ValueError, KeyError, TypeError):
            # The catalog stays as last written. The session may be left on any model it was selecting, so the
            # turn's model, or else the session's own, is selected again below.
            logging.warning("antigravity did not report the effort levels of each model")
            turn.model = turn.model or (acp_option(result.get("configOptions", []), "model") or {}).get("currentValue")
            known = False
    await acp_select(rpc, turn, sid, configs, known)
    turn.sid, turn.caps = sid, caps
    if turn.harness == "grok":
        turn.agents = GrokAgents(sid)
    else:
        offered_models = list(acp_values((acp_option(turn.configs, "model") or {}).get("options", [])))
        home = getattr(turn, "account_home", None)
        brain_dir = (Path(home) / ".gemini/antigravity-cli/brain") if home else None
        turn.agents = AntigravityAgents(
            sid,
            model=getattr(turn, "effective_model", turn.model or ""),
            effort=getattr(turn, "effective_effort", turn.effort or ""),
            offered=offered_models,
            efforts=efforts,
            default_efforts=default_efforts,
            brain_dir=brain_dir,
        )
    note = reload_note(turn, loaded=not opened)
    if note:
        turn.prompt = note + "\n\n" + turn.prompt
    await acp_prompt(rpc, turn)


def host_ended(turn):
    """Why the last host of this driver ended (driver.ENDED_*), or None: none has, in this driver's life."""
    return getattr(getattr(turn, "args", None), "host_ended", None)


def reload_note(turn, loaded):
    """What the driver tells the AI with the first prompt of a new host, when its harness tells it, on loading the
    conversation into a new process, that a server restart stopped its work (agy 1.5.20, driver.RELOAD_NOTICE: every
    load of a conversation with a step), and there was none: the old host ended within this driver's life, for the reason it
    keeps (Turn.host_ended). None on the first host of a driver's life, which follows a real restart (the server's, or
    this AI's driver's), on a new conversation (no load, no notice), and on every harness that says no such thing.
    models/RpcChildAgents.tla NoteOwed, NoFalseNotice; docs/driver-protocol.md, "Antigravity's parked host"."""
    from .driver import RELOAD_NOTICE
    ended = host_ended(turn)
    if turn.harness not in RELOAD_NOTICE or not loaded or not ended:
        return None
    return (f"(nexus: if Antigravity told you just now that your subagents and background tasks were stopped due to a "
            f"server restart, there was no restart. nexus started Antigravity again for this conversation because "
            f"{ended}; what ran in its old process ended with it.)")


async def acp_select(rpc, turn, sid, configs, known, model=True):
    """Selects the turn's model on the ACP session (unless `model` is false: it runs it already), then its effort.
    `known`: the configs say which model the session runs. The session then runs what the turn names."""
    verify = turn.harness == "antigravity" and acp_option(configs, "model") is not None
    if verify:
        # A refused change may still have moved a parked host off its previous settings.
        turn.session_model = turn.session_effort = None
    for _ in range(2):
        configs, effective_model = await _acp_apply(rpc, turn, sid, configs, known, model, verify)
        if not verify:
            break
        # Effort is model-specific. Check both values after the last write, before publishing either.
        actual = (acp_option(configs, "model") or {}).get("currentValue")
        effort = (acp_option(configs, "effort") or {}).get("currentValue")
        if (not effective_model or actual == effective_model) and (not turn.effort or effort == turn.effort):
            break
        if not actual:
            raise Failure("Antigravity did not confirm the model. No prompt was sent.", "other")
        known, model = True, True
    else:
        from .driver import IDENTIFIER

        def label(value):
            return value if isinstance(value, str) and IDENTIFIER.fullmatch(value) else "unknown"

        raise Failure(f"Antigravity reported {label(actual)} ({label(effort)}) after two attempts to select "
                      f"{label(effective_model)} ({turn.effort or 'default'}). No prompt was sent.", "other")
    turn.configs, turn.session_model, turn.session_effort = configs, turn.model, turn.effort
    eff_opt = acp_option(configs, "effort")
    cur_eff = eff_opt.get("currentValue") if isinstance(eff_opt, dict) else None
    effective_effort = turn.effort or (cur_eff if isinstance(cur_eff, str) else "")
    turn.effective_model, turn.effective_effort = effective_model, effective_effort
    agents = getattr(turn, "agents", None)
    if hasattr(agents, "set_parent"):
        offered_models = list(acp_values((acp_option(configs, "model") or {}).get("options", [])))
        agents.set_parent(effective_model, effective_effort, offered=offered_models or None)
    if turn.harness == "grok":
        turn.current_meter().apply_model_window(turn.model or getattr(turn, "current_model_id", None))


async def _acp_apply(rpc, turn, sid, configs, known, model, verify):
    effective_model = turn.model or ""
    if model and turn.model:
        choice = acp_option(configs, "model")
        if choice:
            current = choice.get("currentValue") if known else None
            offered = {opt.get("value") for opt in choice.get("options", [])}
            uses_family_default = (
                turn.model.isalpha()
                and turn.model not in offered
                and isinstance(current, str)
                and current.startswith(turn.model + "-")
            )
            if uses_family_default:
                effective_model = current
            elif current != turn.model:
                reply = await rpc.call(
                    "session/set_config_option",
                    {"sessionId": sid, "configId": choice["id"], "value": turn.model},
                )
                # The effort levels a session lists are those of its model as it is now.
                if isinstance(reply, dict) and isinstance(reply.get("configOptions"), list):
                    configs = reply["configOptions"]
                elif verify:
                    raise Failure("Antigravity did not confirm the selection. No prompt was sent.", "other")
        else:
            await rpc.call("session/set_model", {"sessionId": sid, "modelId": turn.model})
    elif not effective_model:
        cur_m = (acp_option(configs, "model") or {}).get("currentValue")
        if isinstance(cur_m, str):
            effective_model = cur_m
    if verify and effective_model:
        # Never set effort on the wrong model or infer its levels from that model.
        selected = (acp_option(configs, "model") or {}).get("currentValue")
        if not selected:
            raise Failure("Antigravity did not confirm the model. No prompt was sent.", "other")
        if selected != effective_model:
            return configs, effective_model
    if turn.effort:
        config = acp_option(configs, "effort")
        name = "Antigravity" if turn.harness == "antigravity" else "This ACP session"
        if not config:
            raise Failure(f"{name} has no effort levels for {turn.model or 'this model'}; it runs at the model's own.",
                          "other")
        levels = list(acp_values(config.get("options", [])))
        if levels and turn.effort not in levels:
            raise Failure(f"{name} offers {', '.join(levels)} effort for {turn.model or 'this model'}, not {turn.effort}.",
                          "other")
        reply = await rpc.call(
            "session/set_config_option", {"sessionId": sid, "configId": config["id"], "value": turn.effort}
        )
        if isinstance(reply, dict) and isinstance(reply.get("configOptions"), list):
            configs = reply["configOptions"]
        elif verify:
            raise Failure("Antigravity did not confirm the selection. No prompt was sent.", "other")
    return configs, effective_model


def grok_goal(method, params):
    """A Grok goal_updated notification as a protocol goal line, or None.

    Grok 1.0.92 (fixtures/grok-1.0.92-goal.json, grok-1.0.92-goal-pause.json): the overlay is set
    only from `_x.ai/session_notification` `goal_updated` whose status is `active` or `user_paused`
    (the objective), and cleared on `cleared` or `complete`. `budget_limited`, a status answer and
    the typed `/goal` prompt do not set or clear it (docs/goals.md).
    """
    if method != "_x.ai/session_notification" or not isinstance(params, dict):
        return None
    update = params.get("update")
    if not isinstance(update, dict) or update.get("sessionUpdate") != "goal_updated":
        return None
    status = update.get("status")
    if status in ("active", "user_paused"):
        objective = update.get("objective")
        if isinstance(objective, str) and objective:
            return {"state": "set", "text": objective}
        return None
    if status in ("cleared", "complete"):
        return {"state": "cleared"}
    return None


# Antigravity answers a prompt whose agent cannot start with that error as the reply's text, not as an RPC error, and
# may then hold the prompt open: "agent executor error: building toolbox: tool "mcp_nexus_project_nexus_sprint"
# advertises an invalid parameter schema: ... is not valid regex: ... unsupported Perl syntax: `(?!`" (agy 1.5.16 on
# 2026-11-30, Emma's turns, after a lookahead in nexus_sprint's schema). No turn can run until the cause is fixed.
EXECUTOR_ERROR = "agent executor error:"
SILENT_TURN_ERROR = "model output must contain either output text or tool calls"


def _strip_nexus_lead(prompt):
    """Strips leading (nexus: ...) or [nexus: ...] system notes to inspect the turn's opening envelope."""
    s = (prompt or "").lstrip()
    while True:
        if s.startswith("(nexus:") and ")\n\n" in s:
            s = s.split(")\n\n", 1)[1].lstrip()
        elif s.startswith("[nexus:") and "]\n\n" in s:
            s = s.split("]\n\n", 1)[1].lstrip()
        else:
            break
    return s


def is_wake_or_peer_turn(turn):
    """Whether `turn` opened for a wake (driver wake, Note/Timer nw-* wake) or peer bus message, with no human steer."""
    if getattr(turn, "had_person_steer", False):
        return False
    if getattr(turn, "wake", False) or getattr(turn, "peer", False):
        return True
    body = _strip_nexus_lead(getattr(turn, "prompt", ""))
    line = body.split("\n", 1)[0]
    if (line.startswith("Nexus message from ") or line.startswith("Message from ")) and " (id " in line and line.endswith(")"):
        return line.startswith("Nexus ") or " on the message bus (id " in line
    if re.match(r"^\d+ messages from other AIs waited for you\.", line):
        return True
    if (line.startswith("Note from ") or line.startswith("Timer from ")) and "; id nw-" in line and line.endswith(")"):
        return True
    if line.startswith(WAKE["empty"].removesuffix(".")):
        return True
    return any(re.match(r"^\d+ " + re.escape(noun + WAKE["finished"]) + r"\b", line)
               for noun in WAKE["agents"].values())


def antigravity_silent_completion(turn, exc):
    """Antigravity's empty-model-step ACP error as a clean end_turn result when allowed (wake/peer or post-tool), else None."""
    if getattr(turn, "harness", None) != "antigravity":
        return None
    err = getattr(exc, "rpc_error", None)
    candidates = [str(exc)]
    if isinstance(err, dict):
        candidates.append(str(err.get("message", "")))
        if err.get("data") is not None:
            candidates.append(str(err.get("data")))
    if not any(SILENT_TURN_ERROR in c.lower() for c in candidates):
        return None
    if not (bool(getattr(turn, "tools_used", False)) or is_wake_or_peer_turn(turn)):
        return None
    result = {"stopReason": "end_turn"}
    if isinstance(err, dict):
        usage = err.get("usage")
        if not isinstance(usage, dict) and isinstance(err.get("data"), dict):
            usage = err["data"].get("usage")
        if isinstance(usage, dict):
            result["usage"] = usage
    return result


TOOLBOX_LINE = re.compile(r"agent executor error:\s*building toolbox:[^\r\n]*[\r\n]")
REFUSED_TOOL = re.compile(r'building toolbox: tool "?([^"\s]+)"? advertises an invalid parameter schema')
SERVED_PREFIX = "mcp_nexus_project_"


def executor_failure(said):
    """The turn failure for Antigravity's agent executor error `said`, naming the refused tool when agy named one."""
    lines = [line.strip() for line in said.splitlines() if line.strip()]
    why = " ".join(lines[-1].split())[:200] if len(lines) > 1 else ""
    tool = REFUSED_TOOL.search(said)
    if tool:
        name = tool.group(1).removeprefix(SERVED_PREFIX)
        return Failure(f"Antigravity failed the turn: it refused the nexus tool {name}, whose parameter schema is invalid to agy"
                       + (f" ({why})" if why else "") + ". No turn can run until that tool's schema is fixed.")
    if turn_throttle("antigravity", {"message": said}):
        return rate_limit("antigravity")
    return Failure("Antigravity failed the turn: its agent could not start: " + " ".join(said.split())[:300])


def grok_result_started(method, params, sid):
    if method != "_x.ai/queue/changed" or not isinstance(params, dict) or params.get("sessionId") != sid:
        return False
    running = params.get("runningPromptId")
    return isinstance(running, str) and running.startswith("subagent-completed-")


def acp_update(turn, *, queued_wake=None):
    """The handler of an ACP turn's notifications: its replies, its sub-agents, its quota and, for Grok, its goal.
    On Antigravity a reply that opens with its agent executor error is never shown as the AI's words: it fails the
    turn (executor_failure), once a refused schema or a full toolbox error line arrives, else at step or prompt end."""
    sid, agents = turn.sid, turn.agents
    held = []

    def said(chunk):
        nonlocal held
        if turn.harness == "antigravity" and held is None and chunk.lstrip().startswith("⚠"):
            held = []
        if turn.harness != "antigravity" or held is None:
            turn.delta(chunk)
            return
        held.append(chunk)
        text = "".join(held)
        if text.startswith(EXECUTOR_ERROR):
            # The prompt may stay open on any toolbox failure, including failures before
            # a schema is read. A chunk can end anywhere in a tool name or the cause.
            if REFUSED_TOOL.search(text) or TOOLBOX_LINE.match(text):
                raise executor_failure(text)
        elif not EXECUTOR_ERROR.startswith(text) and not _may_be_antigravity_notice(text):
            release()

    def release():
        nonlocal held
        text, held = "".join(held or []), None
        if text.startswith(EXECUTOR_ERROR):
            raise executor_failure(text)
        if verification_notice(turn.harness, text):
            raise account_verification(_verification_from(text))
        if text:
            turn.delta(text)

    def end_step():
        nonlocal held
        if held:
            release()
        if getattr(turn, "writing", False):
            turn.end()
        if turn.harness == "antigravity":
            held = []

    def update(method, params):
        if queued_wake is not None:
            # The result prompt can start before session/prompt or a steer is acknowledged.
            # A crossing completion belongs to the wake only when its prompt ID matches.
            wake_completion = (method == "_x.ai/session/prompt_complete" and queued_wake
                               and params.get("promptId") == queued_wake[0][1]["runningPromptId"])
            if grok_result_started(method, params, sid) or (
                    queued_wake and (method != "_x.ai/session/prompt_complete" or wake_completion)):
                queued_wake.append((method, params))    # however many: their number never ends the turn
                return
        if agents:
            turn.child_agents(agents.update(method, params))
        if turn.harness == "grok" and method == "_x.ai/models/update":
            grok_models(turn, params, prefer_current=True)
        if (turn.harness == "grok" and method == "_x.ai/session/prompt_complete"
                and params.get("sessionId") == sid):
            grok_completion_limit(params)
        report = grok_goal(method, params) if turn.harness == "grok" and params.get("sessionId") == sid else None
        if report:
            turn.goal(report["state"], report.get("text", ""))
        u = params.get("update", {})
        # Parent activity after a refusal breaks the association with a later
        # cancellation. Child completions and accounting updates do not.
        if (turn.harness == "grok" and getattr(turn, "refusals", None)
                and params.get("sessionId") == sid and isinstance(u, dict)
                and method in ("session/update", "_x.ai/session_notification")
                and u.get("sessionUpdate") in ("agent_message_chunk", "agent_thought_chunk", "user_message_chunk",
                                               "plan", "tool_call", "tool_call_delta_chunk", "subagent_spawned")):
            turn.refusals.clear()
        if method == "session/update" and params.get("sessionId") == sid and isinstance(u, dict):
            su = u.get("sessionUpdate")
            if su in ("tool_call", "tool_call_update"):
                turn.tools_used = True
                subagent_tool = (turn.harness == "antigravity"
                                 and isinstance(u.get("toolCallId"), str) and ":" in u["toolCallId"])
                if not subagent_tool:
                    end_step()
                if turn.harness == "antigravity" and isinstance(u.get("toolCallId"), str):
                    turn.note_acp_tool(u["toolCallId"], u.get("name"), u.get("status"))
            elif su in ("agent_thought_chunk", "plan", "user_message_chunk"):
                end_step()
                if su in ("agent_thought_chunk", "plan") and turn.harness == "antigravity":
                    if hasattr(turn, "note_acp_step_activity"):
                        turn.note_acp_step_activity()
        if (
            method == "session/update"
            and params.get("sessionId") == sid
            and u.get("sessionUpdate") == "agent_message_chunk"
        ) and u["content"].get("type") == "text":
            if turn.harness == "antigravity" and u["content"]["text"]:
                turn.clear_parent_tools(push=False)
                if hasattr(turn, "note_acp_step_activity"):
                    turn.note_acp_step_activity()
            said(u["content"]["text"])
        if turn.harness == "grok" and params.get("sessionId") == sid:
            if method == "session/update":
                meta = params.get("_meta")
                total = meta.get("totalTokens") if isinstance(meta, dict) else None
                if type(total) is int and total > 0:
                    turn.current_meter().set_context(used=total)
            elif (method == "_x.ai/session_notification" and isinstance(u, dict)
                    and u.get("sessionUpdate") in ("response_completed", "turn_completed", "tool_call_delta_chunk")):
                end_step()
                if u.get("sessionUpdate") == "response_completed":
                    usage = u.get("usage")
                    if isinstance(usage, dict):
                        read = usage.get("cache_read_input_tokens")
                        write = usage.get("cache_creation_input_tokens")
                        # response_completed.usage.input_tokens is already uncached input (grok-1.0.92-goal-pause.json).
                        turn.current_meter().add_live_tokens(
                            usage.get("input_tokens"), usage.get("output_tokens"), read, write)
        if method == "session/update" and params.get("sessionId") == sid and u.get("sessionUpdate") == "usage_update":
            turn.current_meter().set_context(used=u.get("used"), window=u.get("size"))
            # ACP's usage_update may carry the session's cumulative cost; Antigravity 1.5.16 gives none
            # (fixtures/antigravity-1.5.16-subagent-spawn.json), so then nothing is said.
            cost = u.get("cost")
            if isinstance(cost, dict) and cost.get("currency") == "USD":
                turn.cost(cost.get("amount"))
            turn.emit_meter()
    update.release = release
    update.end_step = end_step
    return update


async def acp_prompt(rpc, turn):
    """One nexus turn on an ACP host (_acp_prompt). A turn the provider refused until the account is verified shows the
    person the verification link in the tab (tell_verification) and ends as that account's state (account_verification)."""
    try:
        await _acp_prompt(rpc, turn)
    except Failure as exc:
        if turn.harness == "antigravity" and exc.code != VERIFY_CODE:
            details = _error_wants_verification(exc)
            if details is not None:
                exc = account_verification(details or None)
        if exc.code == VERIFY_CODE:
            await tell_verification(turn, exc)
            raise exc from None
        raise


async def _acp_prompt(rpc, turn):
    """One nexus turn on an ACP host that is up: first the turn Grok began itself to give the AI its sub-agents'
    results, if one waits (grok_idle), read to its turn_completed, then, unless this turn opened for that wake, the
    prompt."""
    sid, caps = turn.sid, turn.caps
    own = turn.adopt
    turn.adopt = None
    rpc.interrupt = {"method": "session/cancel", "params": {"sessionId": sid}}
    if own:
        update = acp_update(turn)
        while True:
            method, params = await rpc.event()
            update(method, params)
            u = params.get("update") if isinstance(params.get("update"), dict) else {}
            if (method == "_x.ai/session_notification" and params.get("sessionId") == sid
                    and u.get("sessionUpdate") == "turn_completed" and u.get("prompt_id") == own):
                update.end_step()
                acp_usage(turn, u.get("usage"), replace_live=True)
                break
        if turn.wake:
            return
    queued_wake = [] if turn.harness == "grok" else None
    update = acp_update(turn, queued_wake=queued_wake)
    if (turn.model, turn.effort) != (turn.session_model, turn.session_effort):
        # A model or effort chosen since the host started.
        await acp_select(rpc, turn, sid, turn.configs, False, model=turn.model != turn.session_model)
    takes_image = bool(caps.get("promptCapabilities", {}).get("image"))

    def acp_parts(said):
        body, imgs = with_images(turn, takes_image, prompt=said)
        return [text(body)] + [
            {"type": "image", "mimeType": kind, "data": base64.b64encode(data).decode("ascii")}
            for _, kind, data in imgs
        ]

    parts = acp_parts(turn.prompt)
    if turn.harness == "grok" and take_instructions(turn):
        parts.insert(
            0,
            {
                "type": "resource",
                "resource": {
                    "uri": "nexus://ai/startup",
                    "mimeType": "text/plain",
                    "text": turn.instructions,
                },
            },
        )

    # Messages the server writes into the turn go to the harness as they come: Grok takes them with _x.ai/interject
    # (fixtures/grok-1.0.88-interject-wait.json), Antigravity as a session/prompt it answers in the running turn, so
    # the turn runs on until that one is answered (fixtures/antigravity-1.5.16-subagent-prompt-during.json).
    if turn.harness == "grok":
        into = ("_x.ai/interject", lambda said: {"sessionId": sid, "interjectionId": uuid7(), "text": said})
    else:
        into = ("session/prompt", lambda said: {"sessionId": sid, "prompt": acp_parts(said)})
    if turn.harness == "antigravity":
        turn._acp_live = True
        if hasattr(turn, "note_acp_step_activity"):
            turn.note_acp_step_activity()
    # The calls the driver refuses in this prompt (Rpc.read), kept on the turn: Grok's cancel after one is the end of
    # a turn, never of the session (grok_cancel_after_refusal).
    turn.refusals = rpc.refusals = [] if turn.harness == "grok" else None
    try:
        result = await rpc.call("session/prompt", {"sessionId": sid, "prompt": parts}, update, timeout=None,
                                quota_provider=turn.harness, written=lambda: turn.steering(rpc, *into))
    except Failure as exc:
        result = antigravity_silent_completion(turn, exc)
        if result is None:
            raise
    finally:
        rpc.refusals = None
    await turn.steered_end(rpc, update)
    if queued_wake:
        rpc.events.extend(queued_wake)
    update.release()
    metadata = result.get("_meta")
    if turn.harness == "grok":
        if isinstance(metadata, dict):
            total = metadata.get("totalTokens")
            if type(total) is int and total > 0:
                turn.current_meter().set_context(used=total)
            acp_usage(turn, metadata.get("usage"), replace_live=True)
        else:
            turn.current_meter().finalize_live_tokens()
    else:
        acp_usage(turn, result.get("usage"))
        if turn.harness == "antigravity":
            await antigravity_quota(turn)
    turn.emit_meter()
    if turn.harness == "grok" and isinstance(metadata, dict):
        grok_completion_limit(metadata)
    if grok_cancel_after_refusal(turn, result):
        return
    if result.get("stopReason") != "end_turn":
        raise Failure("The ACP harness ended the turn before completion.")


def grok_cancel_after_refusal(turn, result):
    """Whether a Grok prompt that ended "cancelled" did so over a call the driver refused its own agent in that prompt,
    and if so, said so as the turn's last words (Johnny, 2026-12-15 14:49Z: Grok 4.7 cancelled the whole prompt over
    one call to nexus_project__nexus_board, and the session was marked broken). The refusal stands and nothing is
    replayed: the turn ends completed, naming the tool, and the session stays up. A cancel with no refusal of the
    driver's in its turn, a sub-agent's refusal, and a harness that dies (Rpc.read's Failure) end as they did."""
    refused = getattr(turn, "refusals", None)
    if turn.harness != "grok" or result.get("stopReason") != "cancelled" or not refused:
        return False
    from .driver import REFUSAL
    tool = refused[-1]
    print(f"nexus-rpc-driver: grok turn {turn.number}: cancelled after nexus refused {tool}; the turn ends completed, "
          "the session kept", file=sys.stderr, flush=True)
    turn.end()
    turn.block(f"The turn ended after nexus refused tool {tool}: {REFUSAL}.")
    return True


MUSE_APPROVAL = "promptUnmatched"


def muse_quota(turn, usage):
    """Muse's SubscriptionUsage {window, weekly, tier, observedAtMs}: the window {usedPercent, windowDurationMins,
    resetsAtMs} and the weekly one {usedPercent, resetsAtMs}, usedPercent over 100 when over quota. A window used up says
    when it resets: the latest of them is when the credits come back (as codex_quota reads Codex's)."""
    if not isinstance(usage, dict):
        return
    resets = None
    window = usage.get("window")
    if isinstance(window, dict):
        turn.quota(window.get("windowDurationMins"), window.get("usedPercent"))
    weekly = usage.get("weekly")
    if isinstance(weekly, dict):
        turn.quota(10080, weekly.get("usedPercent"))
    for row in (window, weekly):
        if isinstance(row, dict):
            used, at = row.get("usedPercent"), _ms_reset(row.get("resetsAtMs"))
            if type(used) in (int, float) and used >= 100 and at is not None and (resets is None or at > resets):
                resets = at
    turn.resets_at = resets


# One query of the harness's own usage read, for a usage limit whose failure gave no reset time (Turn.ask_reset;
# Glenn, 2026-12-01: "You can add a load if you have something you can QUERY to get it (once)"). Each reads what the
# driver already reads elsewhere: Muse's usage cache (usage/read, no credential mint), Codex's rate-limit windows
# (account/rateLimits/read, as nexus_rpc.usage does), Grok's billing (_x.ai/billing, as the turn's start does).
# Antigravity's ACP reports no quota at all, so it has none.
async def muse_reset_query(rpc, turn):
    snapshot = await rpc.call("usage/read", {}, optional=True)
    muse_quota(turn, snapshot.get("usage") if isinstance(snapshot, dict) else None)


async def codex_reset_query(rpc, turn):
    snapshot = await rpc.call("account/rateLimits/read", {})
    if isinstance(snapshot, dict):
        codex_quota(turn, (snapshot.get("rateLimitsByLimitId") or {}).get("codex") or snapshot.get("rateLimits"))


async def grok_reset_query(rpc, turn):
    grok_quota(turn, await rpc.call("_x.ai/billing", {}))


RESET_QUERIES = {
    "muse": muse_reset_query,
    "codex": codex_reset_query,
    "grok": grok_reset_query,
    "antigravity": antigravity_reset_query,
}


def muse_usage(turn, params):
    """A session/tokenUsage of the turn, one per model call (fixtures/muse-1.4.25-steer-late.json): promptTokens is the
    prompt counted once under the provider's cache convention, the cache reads and writes inside it; the cumulative
    cost is Muse's own estimate for the session, said only when no leg of it lacked a price (MSP CumulativeCost)."""
    usage = params.get("usage") if isinstance(params.get("usage"), dict) else {}
    read, write = usage.get("cacheReadTokens"), usage.get("cacheWriteTokens")
    turn.tokens(uncached(params.get("promptTokens"), read, write), usage.get("outputTokens"), read, write)
    total = params.get("totalTokens")
    if type(total) is not int:
        pt, ot = params.get("promptTokens"), usage.get("outputTokens")
        total = pt + ot if type(pt) is int and type(ot) is int else None
    if type(total) is int and total >= 0:
        turn.current_meter().set_context(used=total)
    cumulative = params.get("cumulative")
    cost = cumulative.get("cost") if isinstance(cumulative, dict) else None
    if isinstance(cost, dict) and cost.get("partial") is False:
        turn.cost(cost.get("usd"))


def _muse_default_effort(account, model):
    if not isinstance(model, str) or not model:
        return ""
    paths = []
    if isinstance(account, str) and account:
        try:
            paths.append(account_path("muse", account))
        except ValueError:
            pass
    paths.append(catalog_root() / "muse.json")
    for path in paths:
        cached = read_cache(path).get("default_efforts", {}).get(model)
        if isinstance(cached, str) and cached:
            return cached
    return "high" if model.startswith("muse-") else ""


def muse_model(model):
    """session/setModel's model: Muse's WireModelTarget struct (MSP schema ModelSelection: modelId required, providerId,
    profileId and displayLabel optional). Muse 1.4.7 and 1.4.25 both refuse a bare string with -32602 "expected struct
    WireModelTarget"; session/start's modelId stays a string."""
    return {"modelId": model}


async def muse(rpc, turn):
    captured = generation()
    # sessionMcp: Muse refuses a session/start carrying config.mcpServers (the served tools) without it.
    await rpc.call("initialize", {
        "clientInfo": {"name": "nexus", "version": "1"},
        "capabilities": {"experimentalApi": True, "requestedCapabilities": ["sessionMcp"]},
    })
    await rpc.notify("initialized", {})
    first = await refresh_choices(rpc, "muse", turn.account, captured)
    turn.model = turn.model or first
    turn.credential(await turn.provider.subscription_tier(rpc, lambda usage: muse_quota(turn, usage)))
    # promptUnmatched: an action no rule allows comes to the driver as approval/request, which allows once only a tool
    # the driver serves this session and rejects every other (Rpc.read, project_tools.muse_choice). The served tools
    # are the only ones: the empty preset and toolset leave Muse no built-in tool. Under denyUnmatched the policy
    # denied the served tools too, before the driver was asked.
    opts = {"commandId": uuid7(), "workspaceRoot": turn.cwd, "approvalMode": MUSE_APPROVAL}
    # missingInputAssets: a pasted image Muse kept with the conversation and can no longer read is replaced with a
    # marker on resume, never a resume that fails and loses the conversation.
    resume_opts = {"commandId": uuid7(), "sessionId": turn.resume, "excludeItems": True, "missingInputAssets": "report"}
    if getattr(turn, "project_socket", None):
        config = {"mcpServers": {"nexus": {"transport": "stdio", "command": "/usr/bin/nc",
                  "args": ["-U", str(turn.project_socket)], "framing": "lineDelimitedJson"}}}
        opts["config"] = resume_opts["config"] = config
    if turn.model:
        opts["modelId"] = turn.model
    result = await session(
        rpc.call,
        ("session/start", opts),
        ("session/resume", resume_opts),
        turn.resume,
        turn.missing,
        owe_instructions(turn),
    )
    sid = turn.session(result["session"]["sessionId"])
    serve_project_methods(rpc, turn, sid)
    if getattr(turn, "tool_link", None) is not None:
        turn.tool_link.session = sid    # a drop on the driver's side reconnects this session's server (tool_link)
    mode = result["session"].get("approvalMode")
    if not isinstance(mode, dict) or mode.get("mode") != MUSE_APPROVAL:
        # A conversation started before keeps the mode it started with: select this one again.
        await rpc.call("session/setApprovalMode", {"commandId": uuid7(), "sessionId": sid, "mode": MUSE_APPROVAL})
    if turn.model and result["session"].get("modelId") != turn.model:
        await rpc.call("session/setModel", {"commandId": uuid7(), "sessionId": sid, "model": muse_model(turn.model)})
    turn.session_model = turn.model
    await rpc.call("view/subscribe", {"sessionId": sid, "after": result["viewCursor"]})
    # The slots outlive a host: a refused AI's are all free once the sweep has closed its sub-agents (restart).
    # Their limit is the capacity the driver gave Muse (subagent_limit: ais.json max_subagents and the root's own slot).
    from .subagent_limit import DEFAULT as SUBAGENTS_DEFAULT, muse_capacity
    turn.slots = getattr(turn, "slots", None) or SpawnSlots(muse_capacity(getattr(turn, "max_subagents", SUBAGENTS_DEFAULT)))
    turn.slots.restart()
    await muse_sweep(rpc, sid, turn.slots, host_ended(turn))
    turn.sid = sid
    session_model = turn.model or (result["session"].get("modelId") if isinstance(result.get("session"), dict)
                                   and isinstance(result["session"].get("modelId"), str) else "")
    from .muse_account import subagent_roles
    from .worker_types import account_catalog
    turn.agents = MuseAgents(model=session_model, effort=turn.effort or _muse_default_effort(turn.account, session_model),
                             role_models=subagent_roles(account_catalog("muse", getattr(turn, "account", None))))
    await muse_prompt(rpc, turn)


async def muse_turn(rpc, turn, tid, *, steer=True):
    """Reads the turn tid of the session to its end: its replies, its sub-agents and its quota. Messages the
    server writes into it go to Muse as they come (fixtures/muse-1.4.25-steer-wait.json)."""
    sid, agents = turn.sid, turn.agents
    if steer:
        await turn.steering(rpc, "turn/steer", lambda said: {"commandId": uuid7(), "sessionId": sid,
                                                             "expectedTurnId": tid, "input": muse_input(turn, said)})
    await muse_owed(rpc, turn, tid)
    # Muse 1.4.7 reports the provider status on each retry, not on the terminal modelError.
    # Only the most recent retry of this session and turn can explain its final refusal.
    last_retry = None
    # item/delta can name only the item (fixtures/muse-1.4.25-steer-wait.json).
    # Remember which open items belong to this turn, including those opened before a retry.
    open_items = set()
    while True:
        method, params = await rpc.event()
        if method == "usage/changed":
            muse_quota(turn, params.get("usage"))
            continue
        if params.get("sessionId") != sid:
            continue
        if method == "turn/retryScheduled" and params.get("turnId") == tid:
            # errorKind is opaque. A later retry replaces the entire observation, even without a status.
            last_retry = {"errorKind": params.get("errorKind"), "httpStatus": params.get("httpStatus")}
        # A successful model step ends the retry sequence. A later failure can have a different cause.
        elif method == "session/tokenUsage" and params.get("turnId") == tid:
            last_retry = None
            muse_usage(turn, params)
        elif method in ("item/started", "item/completed"):
            item = params.get("item")
            if isinstance(item, dict) and item.get("turnId") == tid:
                last_retry = None
                item_id = item.get("itemId")
                if isinstance(item_id, str):
                    if method == "item/started":
                        open_items.add(item_id)
                    else:
                        open_items.discard(item_id)
        elif method == "item/delta":
            item_id = params.get("itemId")
            if (params.get("turnId") == tid or
                    ("turnId" not in params and isinstance(item_id, str) and item_id in open_items)):
                last_retry = None
        turn.child_agents(agents.update(method, params))
        await muse_recovered(rpc, sid, method, params, host_ended(turn))
        await muse_slots(rpc, turn, method, params, tid)
        if method == "item/completed":
            item = params.get("item")
            if (isinstance(item, dict) and item.get("turnId") == tid and item.get("kind") == "agentMessage"
                    and isinstance(item.get("text"), str)):
                turn.block(item["text"])
        if method == "turn/completed" and params.get("turnId") == tid:
            await turn.steered_end(rpc)
            terminal = params.get("terminal")
            if terminal == "failed" and turn_quota("muse", params.get("error")):
                raise usage_limit(quota_reset("muse", params.get("error")))
            if terminal != "completed":
                error = params.get("error")
                if (terminal == "failed" and isinstance(error, dict)
                        and error.get("kind") == "modelError" and last_retry is not None
                        and last_retry["httpStatus"] in THROTTLE_STATUSES):
                    raise rate_limit("muse")
                raise Failure("Muse did not complete the turn.")
            return


def muse_input(turn, said):
    """MSP TurnInputPart for both turn/start and turn/steer (Muse 1.4.25, `muse schema generate-json-schema`)."""
    body, images = with_images(turn, True, prompt=said)
    return [text(body)] + [muse_image(kind, data) for _, kind, data in images]


def muse_image(kind, data):
    width, height = image_extent(data, kind)
    return {"type": "image", "mediaType": kind, "base64Data": base64.b64encode(data).decode("ascii"),
            "width": width, "height": height}


async def muse_prompt(rpc, turn):
    """One nexus turn on a host that is up: first the turn Muse began itself to give the AI its sub-agents' results,
    if one waits (muse_idle), then, unless this turn opened for that wake, the prompt."""
    sid = turn.sid
    own = turn.adopt
    turn.adopt = None
    if own:
        rpc.interrupt = {"id": -1, "method": "turn/interrupt",
                         "params": {"commandId": uuid7(), "sessionId": sid, "turnId": own}}
        await muse_turn(rpc, turn, own, steer=turn.wake)
    if turn.wake:
        return
    opts = {
        "sessionId": sid,
        "commandId": uuid7(),
        "input": ([text(turn.instructions + "\n\n")] if take_instructions(turn) else [])
        + muse_input(turn, turn.prompt),
        "displayText": turn.prompt,
    }
    if turn.model and turn.model != turn.session_model:
        # A model chosen since the host started.
        await rpc.call("session/setModel", {"commandId": uuid7(), "sessionId": sid, "model": muse_model(turn.model)})
        turn.session_model = turn.model
    if turn.effort:
        opts["reasoningEffort"] = turn.effort
    if hasattr(turn.agents, "set_parent"):
        eff_model = turn.session_model or turn.model or getattr(turn.agents, "parent_model", "") or ""
        turn.agents.set_parent(eff_model, turn.effort or _muse_default_effort(getattr(turn, "account", ""), eff_model))
    result = await rpc.call("turn/start", opts, quota_provider=turn.harness)
    tid = result["turnId"]
    rpc.interrupt = {
        "id": -1,
        "method": "turn/interrupt",
        "params": {"commandId": uuid7(), "sessionId": sid, "turnId": tid},
    }
    await muse_turn(rpc, turn, tid)


async def muse_idle(rpc, turn):
    """The host between turns while sub-agents outlive the last one (driver.Turn.idle): reads its notifications, so
    each sub-agent's tool calls are approved and its end is counted, until Muse begins a turn of its own, which it does
    to give the AI the results once its sub-agents have them (fixtures/muse-1.4.25-subagent-after-turn.json). That
    turn's start is left for the nexus turn that takes it (muse_prompt); returns the wake's prompt: the results as the
    session shows them. Muse begins no such turn after the AI's turn was interrupted: it gives the results with the next
    prompt instead (fixtures/muse-1.4.25-subagent-interrupt-wait.json)."""
    sid, agents = turn.sid, turn.agents
    done = {}
    while True:
        method, params = await rpc.event()
        if method == "usage/changed":
            muse_quota(turn, params.get("usage"))
            continue
        if params.get("sessionId") != sid:
            continue
        turn.child_agents(agents.update(method, params))
        await muse_recovered(rpc, sid, method, params, host_ended(turn))
        await muse_slots(rpc, turn, method, params)
        item = params.get("item") if isinstance(params.get("item"), dict) else {}
        if item.get("kind") == "subagent" and item.get("controlStatus") == "resultReady":
            result = item.get("result") if isinstance(item.get("result"), dict) else {}
            name = item.get("role") or item.get("subagentId") or "sub-agent"
            summary = result.get("summary") or result.get("text") or result.get("errorKind") or "no result text"
            done[item.get("itemId")] = f"{name}: {summary}" if isinstance(summary, str) else name
        if method == "turn/started" and isinstance(params.get("turnId"), str):
            rpc.events.appendleft((method, params))
            turn.adopt = params["turnId"]
            return woke(list(done.values()))


async def grok_idle(rpc, turn):
    """The host between turns while sub-agents outlive the last one (driver.Turn.idle), as muse_idle: Grok reports
    each one's end (subagent_finished, its output the result) and then begins a turn of its own to give the AI the
    results, a queue/changed naming the prompt it runs (fixtures/grok-1.0.88-subagent-after-turn.json); that is left
    for the nexus turn that takes it (acp_prompt).

    Never calls acp_update(turn) here: no turn is open between turns, so a late or child session/update
    agent_message_chunk must never emit `text` or `text-end` for the previous turn (Johnny, 2026-12-14: turn 1578
    protocol violation ended the driver and killed running sub-agents)."""
    sid, agents = turn.sid, turn.agents
    while True:
        method, params = await rpc.event()
        if agents:
            turn.child_agents(agents.update(method, params, idle=True))
        if method == "_x.ai/models/update":
            grok_models(turn, params, prefer_current=True)
        if params.get("sessionId") == sid:
            report = grok_goal(method, params)
            if report:
                turn.goal(report["state"], report.get("text", ""))
        running = params.get("runningPromptId")
        if (method == "_x.ai/queue/changed" and params.get("sessionId") == sid and isinstance(running, str)
                and running):
            rpc.events.appendleft((method, params))
            turn.adopt = running
            return agents.take_wake() if agents else woke([])


def sentence_cut(text, limit):
    """`text` whole when it fits in `limit` characters; else its start within the limit, ended at the last sentence end
    there (., ! or ? before a space or the end), else at the last word boundary, else at the limit: never mid-sentence
    when a sentence ends in time (rough edge 5, 2026-12-08)."""
    if len(text) <= limit:
        return text
    for i in range(limit - 1, -1, -1):
        if text[i] in ".!?" and (i + 1 == len(text) or text[i + 1].isspace()):
            return text[:i + 1]
    space = max(text.rfind(" ", 0, limit + 1), text.rfind("\n", 0, limit + 1))
    return text[:space].rstrip() if space > 0 and text[:space].strip() else text[:limit]


def woke(results, *, count=None):
    """The wake summary the session shows, counting even results beyond the display limit."""
    if count is None:
        count = len(results)
    if not count:
        return WAKE["empty"]
    noun = WAKE["agents"]["one" if count == 1 else "many"]
    limit = WAKE["maxChars"]
    lines = [r if len(r) <= limit else sentence_cut(r, limit - 2) + " …" for r in results[:WAKE["maxLines"]]]
    return (f"{count} {noun}" + WAKE["finished"] + WAKE["intro"]
            + "\n".join(WAKE["bullet"] + line for line in lines))


# What a parked host (driver.PARKS) sends that is work of its own: a session's text, thought, plan or tool, or a
# message put into it. Anything else it may send between turns (its usage, commands, modes, config, session info)
# is not.
OWN_WORK = {"agent_message_chunk", "agent_thought_chunk", "user_message_chunk", "tool_call", "tool_call_update",
            "plan"}


def own_work(method, params):
    """Whether a notification read from a parked host (driver.Turn.parked_idle) is the harness at work with no turn
    open: then the driver ends the host, so nothing runs while the AI shows stopped (models/RpcChildAgents.tla
    ParkedQuiet)."""
    update = params.get("update") if method == "session/update" else None
    return isinstance(update, dict) and update.get("sessionUpdate") in OWN_WORK


BACKENDS = {"codex": codex, "antigravity": acp, "grok": acp, "muse": muse}
# The harnesses whose host outlives a turn while its sub-agents run (driver.Turn.run), or is parked (driver.PARKS):
# the next turn on it, and what it does between turns.
PROMPTS = {"muse": muse_prompt, "grok": acp_prompt, "codex": codex_prompt, "antigravity": acp_prompt}
IDLE = {"muse": muse_idle, "grok": grok_idle, "codex": codex_idle}
