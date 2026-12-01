"""Driver errors to message ids (docs/policy.md, "Classifying driver errors").

A driver's error (docs/driver-protocol.md: a code, a cause and a fix) and the server's own reports of a driver that
failed are raw text from deep inside nexus. nexus-server hands each one's code and cause here and gets back a message
id (src/server/driver_messages.h driverMessageId): the id decides what the person is told (driverMessageShown) and the
words conversation.star's "driver_error" notice gives it (config.json driver_messages).

RULES is tried in order, and the first rule whose code and any one of whose words match wins. A rule with no codes
takes any code; a rule with no words is decided by its code alone. Words are lower-case and match anywhere in the
cause, ignoring ASCII case only. The specific before the general: a report that quotes a launcher's or a sign-in's
cause (the server's "stopped starting ... The last: <cause>") is told by that cause; then what the server says of a
driver that failed; then the harnesses' many ways of saying one thing.

Every rule has a case in tests/server/driver_message_cases.json, which fails when a rule is dropped, moved or changed.
"""

# The id of an error no rule maps (src/server/driver_messages.h kUnrecognized).
UNRECOGNIZED = "unrecognized"

RULES = [
    {"id": "session_fresh", "codes": ["session-fresh"], "words": []},
    {"id": "home_unreadable", "codes": [], "words": ["home folder (", "home folder "]},
    {"id": "launcher_setup", "codes": [], "words": ["nexus driver policy:"]},
    {"id": "sign_in_needed", "codes": ["no-credential"], "words": []},
    {"id": "usage_limit", "codes": ["usage-limit", "model-limit"], "words": []},
    {"id": "usage_limit", "codes": [], "words": ["exhausted its included usage"]},
    {"id": "rate_limited", "codes": [], "words": ["rate limit"]},
    {"id": "subscription_required", "codes": [], "words": [
        "subscription",
        "billing",
        "api key",
        "billing an api",
        "overage",
        "paid extra usage",
        "would bill",
    ]},
    {"id": "conversation_too_long", "codes": [], "words": [
        "prompt is too long",
        "context length",
        "context window",
        "too many tokens",
        "conversation is too long",
    ]},
    {"id": "conversation_not_resumed", "codes": ["session-not-found"], "words": []},
    {"id": "conversation_not_resumed", "codes": [], "words": [
        "could not find the saved conversation",
        "does not know the session",
        "could not be resumed",
    ]},
    # The server's notice that it stopped starting a driver after failures in a row (kStartsHeldCode).
    {"id": "driver_keeps_failing", "codes": ["starts-held"], "words": []},
    {"id": "driver_keeps_failing", "codes": [], "words": ["stopped starting"]},
    {"id": "server_stopping", "codes": [], "words": ["nexus-server is stopping"]},
    {"id": "model_unavailable", "codes": [], "words": ["no such model", "did not take the model"]},
    {"id": "effort_unavailable", "codes": [], "words": ["effort"]},
    {"id": "setting_refused", "codes": [], "words": ["setting is not a harness identifier"]},
    {"id": "image_not_seen", "codes": [], "words": ["pasted image"]},
    {"id": "version_unsupported", "codes": [], "words": [
        "this antigravity version",
        "this grok version",
        "cannot accept ai context",
        "cannot append ai instructions",
    ]},
    {"id": "working_folder", "codes": [], "words": ["cannot work in "]},
    {"id": "workspace_limit", "codes": [], "words": [
        "workspace limit",
        "limit to its directory",
        "limited to its directory",
        "workspace file tools",
        "sandbox",
        "bwrap",
        "apparmor",
        "permission profile",
    ]},
    {"id": "account_setup", "codes": [], "words": [
        "the account ",
        "home is not set",
        "account directory",
        "private chat directory",
        "an account name",
    ]},
    {"id": "startup_arguments", "codes": [], "words": [
        "invalid startup arguments",
        "fix the driver's line",
        "no program is configured",
        "could not be started",
    ]},
    {"id": "login_unconfirmed", "codes": [], "words": [
        "verified claude login",
        "verified account credential",
        "verified email",
        "could not verify",
        "did not confirm",
        "browser-linked account",
        "personal workspace",
        "signed out",
        "provider sign-in",
        "login cannot be used",
    ]},
    {"id": "protocol_mismatch", "codes": ["protocol"], "words": []},
    {"id": "protocol_mismatch", "codes": [], "words": [
        "driver protocol",
        "the server sent",
        "server message arrived",
        "send of turn",
        "line the server refused",
        "line the driver refused",
        "wrote a second hello",
        "before its hello",
        "in its hello",
    ]},
    # The server's own reports of a driver that failed (kServerCode, Supervisor::abandon).
    {"id": "driver_crashed", "codes": ["server"], "words": [
        "'s driver exited",
        "'s driver was ended by signal",
        "closed its",
    ]},
    {"id": "harness_unresponsive", "codes": [], "words": [
        "rpc",
        "pending notifications",
        "unexpected response",
        "invalid session id",
        "non-text output",
        "did not say hello",
        "did not end the stopped turn",
        "ended the turn before completion",
        "did not complete the turn",
        "harness did not start",
        "the harness refused",
        "isolated harness could not start",
        "cannot listen on 127.0.0.1",
    ]},
    {"id": "turn_failed", "codes": [], "words": [
        "failed the turn",
        "ended the turn with an error",
        "the driver failed",
        "did not stop the turn",
    ]},
]

def _fold(text):
    # ASCII case only, as the words are matched: lower() folds Unicode too, and two letters outside ASCII fold into it
    # (U+0130 to "i" and a combining dot, the Kelvin sign U+212A to "k"), so each becomes a character that matches no
    # word first. Every other letter lower() changes stays outside ASCII, and no word holds one.
    return text.replace("İ", "�").replace("K", "�").lower()

def rule_of(code, cause):
    """The index in RULES of the rule that classifies an error of `code` whose cause is `cause`, or -1."""
    folded = _fold(cause)
    for index, rule in enumerate(RULES):
        if rule["codes"] and code not in rule["codes"]:
            continue
        if not rule["words"]:
            return index
        for word in rule["words"]:
            if word in folded:
                return index
    return -1

def message_id(code, cause):
    """The message id of an error of `code` whose cause is `cause`: the first matching rule's, else UNRECOGNIZED."""
    index = rule_of(code, cause)
    return RULES[index]["id"] if index >= 0 else UNRECOGNIZED

def message_ids():
    """Every id message_id can give, in the order of RULES, UNRECOGNIZED last."""
    ids = []
    for rule in RULES:
        if rule["id"] not in ids:
            ids.append(rule["id"])
    return ids + [UNRECOGNIZED]
