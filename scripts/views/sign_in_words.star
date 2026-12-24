"""Words for the sign-in on the server (roadmap row 2.5, t-sp-sign-in).

The engine (app/engine/sign_in_route.cpp) starts the vendor's login in the seat's wall when the person asks for
it (/signin, or /account naming the session's own account), and says what happens in the session's conversation:
each line the login printed that the person needs (its link or its code), then whether it signed in. The engine
sends facts (the account, its provider, a line, how the run ended), never a sentence.

v1.0.80 shows the link on the sign-in card and never writes it into a conversation (src/sync/hub.cpp
signInExited, noteAccount); v2 has no card yet, so the conversation is where the person sees it. Only the lines
that carry a link or a code are shown: the rest of the vendor's output is dropped, as v1's runner drops it
(src/server/signin_runner.h).
"""

def _named(account, email):
    if email:
        return email + " (" + account + ")"
    return account

def prompt_refused(account, email):
    """v1's refusal of the person's prompt while signed out (src/sync/hub.cpp:2770-2776), word for word."""
    return "Sign in to " + _named(account, email) + " in nexus before sending a prompt."

def login_started(account, provider):
    return "Signing in to " + account + " with " + provider + "'s own sign-in. Open the link it gives, and enter its code if it shows one."

def login_running(account):
    return "A sign-in to " + account + " is already under way: finish it with the link and code above."

def login_unavailable(account, provider, why):
    if why == "no-login":
        return "nexus cannot sign in to " + account + " here yet: " + provider + "'s sign-in is not run by this server. Once its login is renewed, your next prompt tries it."
    if why == "no-runner":
        return "nexus cannot sign in to " + account + " now: this server cannot run a program in the AI's wall."
    return "Could not start the sign-in to " + account + ": " + why

def _strip_escapes(line):
    out = ""
    i = 0
    n = len(line)
    for _ in range(n):
        if i >= n:
            break
        c = line[i]
        if c == "\x1b":
            # An escape sequence: ESC [ ... final letter, or ESC and one more byte.
            i += 1
            if i < n and line[i] == "[":
                i += 1
                for _ in range(n):
                    if i >= n or line[i].isalpha():
                        break
                    i += 1
            i += 1
            continue
        if c != "\r":
            out += c
        i += 1
    return out

def login_line(provider, line):
    """The line of the vendor's sign-in output to show the person, or "" for none: its link, or its code."""
    text = _strip_escapes(line).strip()
    if not text:
        return ""
    lower = text.lower()
    if "https://" in lower or "http://" in lower or "code" in lower:
        return text
    return ""

def login_ended(account, email, outcome, detail):
    """How the sign-in ended: outcome is landed, failed, timed_out, stopped or cancelled."""
    if outcome == "landed":
        if email:
            return "Signed in to " + account + " as " + email + "."
        return "Signed in to " + account + "."
    if outcome == "cancelled":
        return "The sign-in to " + _named(account, email) + " was cancelled. /signin starts it again."
    if outcome == "stopped":
        return "The sign-in to " + _named(account, email) + " ended: the AI was stopped. /signin starts it again."
    if outcome == "timed_out":
        return "The sign-in to " + _named(account, email) + " took too long and was ended. /signin starts it again."
    said = "Could not sign in to " + _named(account, email) + "."
    if detail:
        said += " " + detail
    return said + " /signin starts it again."

def login_exit_detail(exit_code, signaled):
    if signaled:
        return "Its sign-in was ended by a signal."
    return "Its sign-in exited with status " + str(exit_code) + "."

def account_not_this(account):
    return "/account switches accounts in the window; here it signs in to this session's account, " + account + ": /account " + account + " or /signin."

def test_prompt_refused():
    if prompt_refused("acct-a", "") != "Sign in to acct-a in nexus before sending a prompt.":
        fail("primary chat refusal")
    if prompt_refused("acct-b", "pat@example.com") != "Sign in to pat@example.com (acct-b) in nexus before sending a prompt.":
        fail("verified login refusal")

def test_login_line():
    if login_line("codex", "\x1b[94mhttps://auth.example.com/codex/device\x1b[0m\r") != "https://auth.example.com/codex/device":
        fail("link with colour")
    if login_line("grok", "  Enter this one-time code: WXYZ-1234 ") != "Enter this one-time code: WXYZ-1234":
        fail("device code")
    if login_line("muse", "Starting local login server") != "":
        fail("other output is dropped")
    if login_line("muse", "\x1b[2K\r") != "":
        fail("bare escapes say nothing")

def test_login_ended():
    if login_ended("acct-a", "", "landed", "") != "Signed in to acct-a.":
        fail("landed")
    if login_ended("acct-a", "pat@example.com", "landed", "") != "Signed in to acct-a as pat@example.com.":
        fail("landed with email")
    failed = login_ended("acct-a", "", "failed", login_exit_detail(1, False))
    if failed != "Could not sign in to acct-a. Its sign-in exited with status 1. /signin starts it again.":
        fail("failed: " + failed)
    if not login_ended("acct-a", "", "cancelled", "").startswith("The sign-in to acct-a was cancelled."):
        fail("cancelled")
    if login_unavailable("acct-c", "claude", "no-login").find("claude's sign-in") < 0:
        fail("no login line")
