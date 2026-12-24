"""Which account a session goes to when the person picks one, and what is said (v1.0.80 src/sync/hub.cpp Hub::set and
policy/rules/server.star account_command)."""

# "+next" and "+previous": the step in the AI's accounts, in the order ais.json links them.
STEPS = {"+next": 1, "+previous": -1}
WRAP = True

# What an idle AI is told after the switch, "" for nothing.
GO_ON = "Switched to another account. Please continue"

# The harnesses whose sign-in goes to each start by itself, so that an AI may use several of their accounts. The others
# keep one sign-in in the AI's home for that harness.
SEVERAL_ACCOUNTS = ["claude"]

NAMES = {"claude": "Claude", "codex": "Codex", "grok": "Grok", "antigravity": "Antigravity", "muse": "Muse"}

def _named(accounts, name):
    for account in accounts:
        if account["name"] == name:
            return account
    return None

def _shown(account):
    label = account["label"] or account["name"]
    return account["email"] + " (" + label + ")" if account["email"] else label

def choose_account(ask):
    """{"account", "notice", "go_on"} for the account to go to, {"refused": why} or {} for the one it has."""
    ai, current, choice, accounts = ask["ai"], ask["current"], ask["choice"], ask["accounts"]
    if choice.startswith("+"):
        if choice not in STEPS:
            return {"refused": "The account was not changed: there is no account command " + choice[1:] + "."}
        if not accounts:
            return {"refused": "Link an account to " + ai + " in ais.json to switch accounts."}
        names = [a["name"] for a in accounts]
        to = (names.index(current) if current in names else 0) + STEPS[choice]
        choice = names[to % len(names) if WRAP else max(0, min(to, len(names) - 1))]
    if choice == current:
        return {}
    account = _named(accounts, choice)
    if account == None:
        return {"refused": "The account was not changed: " + choice + " is not one of " + ai + "'s accounts. Link it to " +
                           ai + " first: add it to " + ai + "'s \"accounts\" in ais.json and restart nexus."}
    harness = NAMES.get(account["harness"], account["harness"])
    if not account["runs"]:
        return {"refused": "The account was not changed: nexus has no " + harness + " program to run " + choice +
                           " with. Name it in driver-launch.json and restart nexus."}
    if account["harness"] == ask["harness"] and choice != ask["running"] and account["harness"] not in SEVERAL_ACCOUNTS:
        return {"refused": "The account was not changed: " + ai + " has one " + harness +
                           " sign-in at a time, and this session uses it as " + ask["running"] + "."}
    return {"account": choice, "notice": "Switched to " + _shown(account), "go_on": GO_ON}

def _ask(choice, current = "work", harness = "claude", **more):
    accounts = [
        {"name": "work", "label": "Work", "email": "ada@example.com", "harness": "claude", "runs": True},
        {"name": "home", "label": "", "email": "", "harness": "claude", "runs": True},
        {"name": "code", "label": "", "email": "", "harness": "codex", "runs": True},
        {"name": "code-2", "label": "", "email": "", "harness": "codex", "runs": True},
        {"name": "muse", "label": "", "email": "", "harness": "muse", "runs": False},
    ]
    return choose_account(dict({"ai": "ada", "current": current, "running": current, "harness": harness, "choice": choice, "accounts": accounts}, **more))

def test_choose_account():
    cases = [
        ("home", "work", "claude", "home"),
        ("work", "work", "claude", None),
        ("+next", "work", "claude", "home"),
        ("+previous", "home", "claude", "work"),
        ("+next", "gone", "claude", "home"),
        ("code", "work", "claude", "code"),
        ("work", "code", "codex", "work"),
    ]
    for choice, current, harness, want in cases:
        got = _ask(choice, current, harness)
        if got.get("account") != want or "refused" in got:
            fail(repr((choice, current)) + ": " + repr(got))
    if _ask("work", "home")["notice"] != "Switched to ada@example.com (Work)" or _ask("home")["notice"] != "Switched to home":
        fail("the notice names the account as the person knows it")

def test_refused():
    for choice, current, harness, word in [
        ("nobody", "work", "claude", "is not one of ada's accounts"),
        ("muse", "work", "claude", "no Muse program"),
        ("code-2", "code", "codex", "one Codex sign-in"),
        ("+sideways", "work", "claude", "no account command sideways"),
    ]:
        if word not in _ask(choice, current, harness).get("refused", ""):
            fail("took " + choice)
    if "refused" not in choose_account({"ai": "ada", "current": "", "running": "", "harness": "claude", "choice": "+next", "accounts": []}):
        fail("stepped through no accounts")

def test_back_before_the_switch():
    # Chosen while a turn ran on code, then chosen back: the harness has not moved yet.
    if _ask("code", "work", "codex", running = "code").get("account") != "code":
        fail("the way back to the account still running was refused")
