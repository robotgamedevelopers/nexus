# First match wins. A reported launch or login cause outranks the generic
# held-start message quoting it. Empty codes match all codes, empty words
# match the code alone. The host folds ASCII capital letters in the cause.
_RULES = [
    ["session_fresh", ["session-fresh"], []],
    # A toolbox refusal leaves the AI unable to start. Show the cause even if it quotes
    # a more general error such as an RPC failure or a permission problem.
    ["toolbox_failed", ["harness"], ["could not load the nexus toolbox", "refused the nexus tool ",
                                     "building toolbox:", "advertises an invalid parameter schema"]],
    ["home_unreadable", [], ["home folder (", "home folder "]],
    ["launcher_setup", [], ["nexus driver policy:"]],
    # A login that could not be checked because the provider could not be reached (the drivers' reach.py and
    # reach.ts): before sign_in_needed, and never told as one.
    ["provider_access_denied", ["harness"], ["application network permission was revoked"]],
    ["provider_unreachable", ["unreachable"], []],
    ["provider_unreachable", [], ["can't reach "]],
    ["sign_in_needed", ["no-credential"], []],
    # The provider wants the account verified in a browser (Antigravity's VALIDATION_REQUIRED, 2026-12-09): the tab
    # shows the link as the turn's text; the log and the red cursor say why.
    ["account_verification", ["account-verification"], []],
    ["account_verification", [], ["account verification required", "to be verified before it answers"]],
    ["usage_limit", ["usage-limit", "model-limit"], []],
    ["usage_limit", [], ["exhausted its included usage"]],
    ["rate_limited", ["rate-limit"], []],
    ["rate_limited", [], ["rate limit", "overloaded"]],
    # An account drawing on paid extra usage: the person's own choice, said once, and the turn goes on (Glenn,
    # 2026-12-03: "Yes, allow it" and "All accounts should!"). Before the subscription rule, whose words it shares.
    ["extra_usage", ["other"], ["is now using paid extra usage"]],
    ["subscription_required", [], ["subscription", "billing", "api key", "billing an api", "would bill"]],
    ["conversation_too_long", [], ["prompt is too long", "context length", "context window", "too many tokens",
                                   "conversation is too long"]],
    ["conversation_not_resumed", ["session-not-found"], []],
    ["conversation_not_resumed", [], ["could not find the saved conversation", "does not know the session",
                                      "could not be resumed"]],
    ["driver_keeps_failing", ["starts-held"], []],
    ["driver_keeps_failing", [], ["stopped starting"]],
    ["server_stopping", [], ["nexus-server is stopping"]],
    ["model_unavailable", [], ["no such model", "did not take the model"]],
    ["effort_unavailable", [], ["effort"]],
    ["setting_refused", [], ["setting is not a harness identifier"]],
    ["image_not_seen", [], ["pasted image"]],
    ["version_unsupported", [], ["this antigravity version", "this grok version", "cannot accept ai context",
                                 "cannot append ai instructions"]],
    # The Claude driver runs only the person's own claude (drivers/claude/src/claude.ts): none named, one that does not
    # run, or one older than the version nexus measured. Its fix (install, `claude update`, or --claude) is in the log.
    ["claude_not_usable", [], ["no claude executable is named", "--claude ", "the claude executable ",
                               "--version printed no version"]],
    ["working_folder", [], ["cannot work in ", "memory directory"]],
    ["workspace_limit", [], ["workspace limit", "limit to its directory", "limited to its directory",
                             "workspace file tools", "sandbox", "bwrap", "apparmor", "permission profile"]],
    ["account_setup", [], ["the account ", "home is not set", "account directory", "private chat directory",
                           "an account name"]],
    ["startup_arguments", [], ["invalid startup arguments", "fix the driver's line", "no program is configured",
                               "could not be started"]],
    ["login_unconfirmed", [], ["verified claude login", "verified account credential", "verified email",
                               "could not verify", "did not confirm", "browser-linked account", "personal workspace",
                               "signed out", "provider sign-in", "login cannot be used"]],
    ["protocol_mismatch", ["protocol"], []],
    ["protocol_mismatch", [], ["driver protocol", "the server sent", "server message arrived", "send of turn",
                               "line the server refused", "line the driver refused", "wrote a second hello",
                               "before its hello", "in its hello"]],
    ["driver_crashed", ["server"], ["'s driver exited", "'s driver was ended by signal", "closed its"]],
    ["harness_unresponsive", [], ["rpc", "pending notifications", "unexpected response", "invalid session id",
                                  "non-text output", "did not say hello", "did not end the stopped turn", "ended the turn before completion",
                                  "did not complete the turn", "harness did not start", "the harness refused",
                                  "isolated harness could not start", "cannot listen on 127.0.0.1"]],
    ["turn_failed", [], ["failed the turn", "ended the turn with an error", "the driver failed",
                         "did not stop the turn"]],
]

def driver_failure(context):
    code = context["code"]
    cause = context["cause"]
    for message, codes, words in _RULES:
        if codes and code not in codes:
            continue
        if not words:
            return message
        for word in words:
            if word in cause:
                return message
    return "unrecognized"

def driver_failure_ids():
    return {message: True for message, _, _words in _RULES}.keys() + ["unrecognized"]
