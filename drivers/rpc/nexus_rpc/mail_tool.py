"""Server-brokered minimal Mox email tool (nexus_mail, roadmap t-v1-mail-min).

The AI passes only {action, folder, uid, to, subject, body, limit}. The calling AI's own Mox mailbox credential
(MOX_* secret in seat nexus-server) is resolved solely on nexus-server from the authenticated session identity; any
attempt to name another AI, account, mailbox, or MOX_* credential is explicitly refused.
"""
import re

from . import served

MAIL = "nexus_mail"
MAIL_TOOL = served.tool(MAIL)

ACTIONS = ("list", "read", "send", "reply")
FORBIDDEN_CREDENTIAL_KEYS = frozenset({
    "ai", "account", "credential", "secret", "mailbox", "from", "password", "user", "as",
})
CROSS_AI_REFUSAL = (
    "Refused: nexus_mail uses only this AI's own server-held Mox mailbox credential; "
    "naming another AI or credential is not allowed."
)

FOLDER_MAX = 128
SUBJECT_MAX = 250
BODY_MAX = 64000
RECIPIENTS_MAX = 20
RECIPIENT_MAX = 254

_UID_RE = re.compile(r"^[0-9]{1,20}$")
_MOX_CRED_RE = re.compile(r"(?<![A-Za-z0-9_])MOX_[A-Za-z0-9_]+")


class Refused(Exception):
    pass


def _has_control(text):
    return any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in text)


def _has_mox_ref(text):
    return bool(_MOX_CRED_RE.search(text))


def _valid_recipient(addr):
    if not isinstance(addr, str) or len(addr) < 3 or len(addr) > RECIPIENT_MAX or _has_control(addr):
        return False
    if any(ch in addr for ch in (' ', ',', ';', '<', '>', '"', '\\')):
        return False
    if addr.count("@") != 1:
        return False
    local, domain = addr.split("@", 1)
    if not local or not domain or "." not in domain:
        return False
    return not domain.startswith(".") and not domain.endswith(".") and ".." not in domain


def mail_fields(args):
    """Validate nexus_mail arguments and return the normalized `mail` wire dict, or raise Refused."""
    if not isinstance(args, dict):
        raise Refused("nexus_mail arguments must be an object.")
    known = {"action", "folder", "uid", "to", "subject", "body", "limit"}
    for key in args:
        if key in FORBIDDEN_CREDENTIAL_KEYS:
            raise Refused(CROSS_AI_REFUSAL)
        if key not in known:
            raise Refused(f'Unknown field "{key}".')

    action = args.get("action")
    if not isinstance(action, str) or action not in ACTIONS:
        shown = action if isinstance(action, str) else ""
        raise Refused(f'Unknown action "{shown}": use list, read, send, or reply.')

    folder = None
    if "folder" in args and args["folder"] is not None:
        raw_folder = args["folder"]
        if not isinstance(raw_folder, str) or not raw_folder or len(raw_folder.encode("utf-8")) > FOLDER_MAX or _has_control(raw_folder):
            raise Refused("folder must be 1 to 128 printable characters without line breaks.")
        if _has_mox_ref(raw_folder):
            raise Refused(CROSS_AI_REFUSAL)
        folder = raw_folder

    uid = None
    if "uid" in args and args["uid"] is not None:
        raw_uid = args["uid"]
        if not isinstance(raw_uid, str) or not _UID_RE.fullmatch(raw_uid):
            raise Refused("uid must be 1 to 20 digits.")
        if _has_mox_ref(raw_uid):
            raise Refused(CROSS_AI_REFUSAL)
        uid = raw_uid

    to_list = None
    if "to" in args and args["to"] is not None:
        raw_to = args["to"]
        if not isinstance(raw_to, list) or len(raw_to) > RECIPIENTS_MAX:
            raise Refused("to must be a list of 1 to 20 recipient email addresses.")
        for addr in raw_to:
            if not isinstance(addr, str):
                raise Refused("each recipient in to must be a valid email address without header breaks.")
            if _has_mox_ref(addr):
                raise Refused(CROSS_AI_REFUSAL)
            if not _valid_recipient(addr):
                raise Refused("each recipient in to must be a valid email address without header breaks.")
        to_list = list(raw_to)

    subject = None
    if "subject" in args and args["subject"] is not None:
        raw_subject = args["subject"]
        if not isinstance(raw_subject, str):
            raise Refused("subject must be text.")
        if _has_mox_ref(raw_subject):
            raise Refused(CROSS_AI_REFUSAL)
        if not raw_subject or len(raw_subject.encode("utf-8")) > SUBJECT_MAX or _has_control(raw_subject):
            raise Refused("subject must be 1 to 250 characters without line breaks or control characters.")
        subject = raw_subject

    body = None
    if "body" in args and args["body"] is not None:
        raw_body = args["body"]
        if not isinstance(raw_body, str) or not raw_body or len(raw_body.encode("utf-8")) > BODY_MAX or "\x00" in raw_body:
            raise Refused("body must be 1 to 64000 bytes without NUL bytes.")
        body = raw_body

    limit = None
    if "limit" in args and args["limit"] is not None:
        raw_limit = args["limit"]
        if isinstance(raw_limit, bool) or not isinstance(raw_limit, int) or raw_limit < 1 or raw_limit > 50:
            raise Refused("limit must be an integer from 1 to 50.")
        limit = raw_limit

    if action == "list":
        if any(x is not None for x in (uid, to_list, subject, body)):
            raise Refused("list takes only action, optional folder, and optional limit (1..50).")
        fields = {"action": "list"}
        if folder is not None:
            fields["folder"] = folder
        if limit is not None:
            fields["limit"] = limit
        return fields

    if action == "read":
        if any(x is not None for x in (to_list, subject, body, limit)):
            raise Refused("read takes only action, uid, and optional folder.")
        if uid is None:
            raise Refused("read requires uid (1 to 20 digits).")
        fields = {"action": "read", "uid": uid}
        if folder is not None:
            fields["folder"] = folder
        return fields

    if action == "send":
        if any(x is not None for x in (folder, uid, limit)):
            raise Refused("send takes only action, to, subject, and body.")
        if not to_list:
            raise Refused("send requires 1 to 20 recipient email addresses in to.")
        if subject is None:
            raise Refused("send requires subject (1 to 250 characters, no line breaks or control characters).")
        if body is None:
            raise Refused("send requires non-empty body (at most 64000 bytes, no NUL bytes).")
        return {"action": "send", "to": to_list, "subject": subject, "body": body}

    # reply
    if limit is not None:
        raise Refused("reply does not take limit.")
    if uid is None:
        raise Refused("reply requires uid (1 to 20 digits).")
    if to_list is not None and len(to_list) == 0:
        raise Refused("to, when given on reply, must contain 1 to 20 recipient email addresses.")
    if body is None:
        raise Refused("reply requires non-empty body (at most 64000 bytes, no NUL bytes).")
    fields = {"action": "reply", "uid": uid, "body": body}
    if folder is not None:
        fields["folder"] = folder
    if to_list is not None:
        fields["to"] = to_list
    if subject is not None:
        fields["subject"] = subject
    return fields
