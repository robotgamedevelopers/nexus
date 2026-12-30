"""Words for secrets and sign-ins: the card's, the notices in a tab, and what a dropped value is told by.

The server and the window send facts and codes (app/signin/signin_hub.h own_words, refusal, act_refusal;
app/signin/signin.h code_refusal; app/engine/window_secrets.h); every sentence is here, as v1.0.80 said it
(src/sync/hub.cpp, src/sync/secrets.cpp, src/sync/signin.cpp, src/frame_host.cpp, policy/rules/config.json ui_text).
No value, address or typed code is ever given to this file.
"""

_PROVIDERS = {
    "claude": "Claude",
    "antigravity": "Antigravity",
    "grok": "Grok",
    "muse": "Muse",
    "codex": "Codex",
}

def provider_name(provider):
    return _PROVIDERS.get(provider, provider)

def own_words(own, account, what):
    """What the card says when nexus itself asks, or for a vault entry, where no AI's reason is shown."""
    if own == "login-missing":
        return account + " has no login it can use: paste its " + what + " to sign it in"
    if own == "not-one-token":
        return "what was pasted for " + account + "'s " + what + " was not one token: paste it again, alone"
    if own == "window-too-old":
        return account + " has no login, and this nexus window is too old to sign in in the browser: paste its " + what
    if own == "vault-entry":
        return "Enter value for " + what + " (" + account + ")"
    if own == "vault-entry-child":
        return "a sub-agent asks: enter value for " + what + " (" + account + ")"
    return ""

def ask_line(asker, account, what, why, own):
    """What an ask's card says: the asker's reason, else what it is for; an AI's name before it (src/view.cpp askLine).

    An entry of the AI's vault always says that it is one, whatever its reason: it is never taken for a login."""
    line = own_words(own, account, what)
    if own in ("vault-entry", "vault-entry-child") and why:
        line = line + ": " + why
    elif why:
        line = why
    if not line:
        line = account + ": " + what if account else what
    return asker + ": " + line if asker else line

_SHAPES = {
    "nothing": lambda what: "nothing was pasted",
    "too-long": lambda what: "what was pasted is longer than any key or token (at most 16 KiB): paste the " + what + " alone",
    "not-one-token": lambda what: "what was pasted is not one token (it holds a space, a line break or a character that is not plain ASCII): paste the " + what + " alone",
    "vault-too-long": lambda what: "what was pasted for " + what + " is over 64 KiB",
    "not-one-line": lambda what: "what was pasted for " + what + " must be a single line without line breaks or NUL bytes",
}

def secret_dropped(id, account, what, cause):
    """A line in the asker's session: a value the person gave was dropped, or its request ended with it."""
    request = "secret request " + id + ": " + account + "'s " + what + " "
    if cause == "retired":
        return request + "was not asked for any longer: this account now requires verified sign-in, so sign it in in the browser instead"
    if cause == "retired-held":
        return request + "that arrived was not stored: this account now requires verified sign-in, so sign it in in the browser instead"
    why = _SHAPES.get(cause)
    return request + "was not stored" + ("" if why == None else ": " + why(what))

def switch_not_made(account, stays):
    """A line in a session that waited to move to an account whose sign-in ended without a login."""
    return "The sign-in to " + account + " did not finish; this conversation stays on " + (stays or "no account") + "."

def sign_in_unavailable(account):
    """What /signin says where this server can neither run the account's sign-in nor take its login by a paste."""
    if not account:
        return "This conversation has no account to sign in."
    return "nexus cannot sign " + account + " in here: its provider's program is not set up on the server."

def sign_in_home_taken(ai, provider, account, holder):
    """What /signin says where the login would take the place of another account's (one login for an AI and provider yet)."""
    name = provider_name(provider)
    return ("nexus did not sign " + account + " in: " + ai + "'s " + name + " login is the account " + holder +
            "'s, and this one would replace it. An AI has one login for " + name + " so far: set this conversation to " + holder +
            ", or give " + account + " to another AI.")

_NOTICES = {
    "reconnect": "Reconnect to the nexus server to sign in. Your draft is kept.",
    "other-tab": "Continue this sign-in in the tab that started it.",
    "opening": "Opening the sign-in page…",
    "bad-address": "The sign-in address failed validation.",
    "server-machine": "Open nexus on the server machine to sign in.",
    "callback-gone": "The sign-in callback is no longer waiting. Retry when this attempt ends.",
    "no-browser": "The sign-in page could not be opened in your browser.",
    "no-code-wanted": "No sign-in is waiting for a code. Start the sign-in again from the account's tab.",
    "code-sent": "A code was already sent for this sign-in. Wait for it to finish, or start again when it ends.",
    "code-not-yet": "This sign-in is not waiting for a code yet. Open the sign-in page and finish it first.",
    "not-a-code": "That is not a sign-in code. Paste the code the sign-in page shows, on one line.",
    "session-changed": "The selected session or its sign-in changed. Use the current account's sign-in.",
    "offer-changed": "The sign-in offer changed or could not be created. Retry the current account.",
    "no-sign-in": "this server does not sign accounts in in the window",
}

def notice_text(notice, device_code = ""):
    """A sign-in's line at the end of its tab's conversation: notice is {code, account, provider, detail}."""
    code = notice["code"]
    provider = provider_name(notice["provider"])
    if code == "other-window":
        return "This sign-in is open in another nexus window."
    if code == "device-code":
        return "Enter the code " + device_code + " on the " + provider + " page that opened, and approve it there. nexus finishes signing in by itself."
    if code == "device-wait":
        return "Waiting for the " + provider + " sign-in page from the server. If none opens, open nexus on the server machine to sign in."
    if code == "cannot-paste":
        return notice["account"] + " signs in with a code pasted into nexus, which this window cannot take. Update this nexus window, or press Sign in in an updated one."
    if code == "code-not-finished":
        page = "Google" if notice["provider"] == "antigravity" else provider
        return provider + " did not complete sign-in after you submitted the code. Press Enter to open a fresh " + page + " sign-in page."
    if code == "home-taken":
        return (provider + "'s login here is the account " + notice["detail"] + "'s, and signing " + notice["account"] +
                " in would replace it. An AI has one login for " + provider + " so far.")
    if code == "gate-failed":
        return notice["detail"]
    return _NOTICES.get(code, "")

_PAGE = {
    "title": "Sign in to {provider} · nexus",
    "heading": "Sign in to {provider}",
    "account": "nexus account {account}",
    "code": "Verification code",
    "link": "Open {provider} sign-in",
    "waiting": "Waiting for {provider}…",
    "open": "Complete sign-in with {provider}.",
    "saving": "Finishing sign-in…",
    "done": "Signed in. Return to nexus.",
    "failed": "Sign-in ended. Return to nexus to try again.",
    "refused": "{provider} refused: device code login is not enabled for its server. Sign in from nexus on the server machine.",
    "closed": "Sign-in closed. Return to nexus.",
}

def sign_in_page(part, provider, account):
    """The words of the private page a sign-in is finished from (app/signin/login_page.h), one part at a time."""
    return _PAGE.get(part, "").replace("{provider}", provider_name(provider)).replace("{account}", account)

def sign_out_no_account():
    """What /logout says with no confirmed account (v1.0.80 src/frame_host.cpp logoutTarget)."""
    return "The server has not confirmed a selected account for this conversation."

def sign_out_sign_in_running(account):
    """What /logout says while the account's sign-in runs (v1.0.80 src/server/server.cpp signOutWith)."""
    return "Finish the browser sign-in for this account, then retry /logout."

def sign_out_busy(account):
    """What /logout says while the account's work runs (v1.0.80 src/server/drivers.cpp retireForSignOut)."""
    return "Finish or stop the work using " + account + ", then retry /logout."

def sign_out_retire_failed(account):
    """What /logout says when an idle driver cannot be retired (v1.0.80 drivers.cpp retireForSignOut)."""
    return "nexus could not retire the driver for " + account + ". Check the server and retry /logout."

def sign_out_failed(account, reason):
    """What /logout says when the saved login cannot be removed (v1.0.80 secret_files.cpp forgetClaude)."""
    return "Could not log out of " + account + ": " + reason

def test_sign_out_words():
    if sign_out_no_account() != "The server has not confirmed a selected account for this conversation.":
        fail("no confirmed account")
    if sign_out_sign_in_running("acct-a") != "Finish the browser sign-in for this account, then retry /logout.":
        fail("a sign-in running")
    if sign_out_busy("acct-a") != "Finish or stop the work using acct-a, then retry /logout.":
        fail("work running")
    if sign_out_retire_failed("acct-a") != "nexus could not retire the driver for acct-a. Check the server and retry /logout.":
        fail("a driver not retired")
    if sign_out_failed("acct-a", "gone") != "Could not log out of acct-a: gone":
        fail("a removal refused")

def test_sign_in_page_words():
    if sign_in_page("title", "codex", "acct-a") != "Sign in to Codex · nexus" or sign_in_page("account", "grok", "acct-a") != "nexus account acct-a":
        fail("the page names its provider and account")
    for part in ["title", "heading", "account", "code", "link", "waiting", "open", "saving", "done", "failed", "refused", "closed"]:
        if sign_in_page(part, "muse", "acct-a") == "" or "{" in sign_in_page(part, "muse", "acct-a"):
            fail("no words for " + part)

def test_card_words():
    if own_words("vault-entry", "acct-a", "EXAMPLE_KEY") != "Enter value for EXAMPLE_KEY (acct-a)":
        fail("a vault entry")
    if own_words("login-missing", "acct-a", "oauth-token") != "acct-a has no login it can use: paste its oauth-token to sign it in":
        fail("a missing login")
    if own_words("", "acct-a", "oauth-token") != "":
        fail("an AI's own reason has no words of nexus's")

def test_a_sub_agents_ask_says_so():
    if ask_line("ada", "acct-a", "K", "", "vault-entry-child") != "ada: a sub-agent asks: enter value for K (acct-a)":
        fail("a sub-agent's ask")
    if ask_line("ada", "acct-a", "K", "for the push", "vault-entry-child") != "ada: a sub-agent asks: enter value for K (acct-a): for the push":
        fail("a sub-agent's ask, with its reason")

def test_an_entry_never_passes_for_a_login():
    if ask_line("ada", "acct-a", "K", "sign me in", "vault-entry") != "ada: Enter value for K (acct-a): sign me in":
        fail("an entry says it is one, before its reason")
    if ask_line("ada", "acct-a", "oauth-token", "to sign in", "") != "ada: to sign in" or ask_line("", "acct-a", "oauth-token", "", "") != "acct-a: oauth-token":
        fail("the reason, or what it is for")

def test_every_shape_and_notice_is_worded():
    for cause in ["nothing", "too-long", "not-one-token", "vault-too-long", "not-one-line", "retired", "retired-held"]:
        if secret_dropped("4", "acct-a", "oauth-token", cause).endswith("was not stored"):
            fail("no words for " + cause)
    codes = ["reconnect", "other-tab", "opening", "bad-address", "server-machine", "callback-gone", "no-browser",
             "no-code-wanted", "code-sent", "code-not-yet", "not-a-code", "session-changed", "offer-changed", "no-sign-in",
             "other-window", "device-code", "device-wait", "cannot-paste", "code-not-finished", "home-taken"]
    for code in codes:
        if notice_text({"code": code, "account": "acct-a", "provider": "grok", "detail": ""}, "WXYZ-1234") == "":
            fail("no words for " + code)

def test_dropped_value():
    said = secret_dropped("4", "acct-a", "oauth-token", "not-one-token")
    if not said.startswith("secret request 4: acct-a's oauth-token was not stored: what was pasted is not one token"):
        fail(said)
    if switch_not_made("acct-b", "") != "The sign-in to acct-b did not finish; this conversation stays on no account.":
        fail("a switch not made")
