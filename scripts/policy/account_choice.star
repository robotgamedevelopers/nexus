"""Which account a session goes to when the person picks one, and what is said (v1.0.80 src/sync/hub.cpp Hub::set and
policy/rules/server.star account_command)."""

# "+next" and "+previous": the step in the AI's accounts, in the order ais.json links them.
STEPS = {"+next": 1, "+previous": -1}
WRAP = True

# What an idle AI is told after the switch, "" for nothing.
GO_ON = "Switched to another account. Please continue"

NAMES = {"claude": "Claude", "codex": "Codex", "grok": "Grok", "antigravity": "Antigravity", "muse": "Muse"}

def _named(accounts, name):
    for account in accounts:
        if account["name"] == name:
            return account
    return None

def _shown(account):
    """The account as the person knows it."""
    label = account["label"] or account["name"]
    return account["email"] + " (" + label + ")" if account["email"] else label

def _refused(ask, account):
    """Why the session cannot go to a linked account; None when it can."""
    harness = NAMES.get(account["harness"], account["harness"])
    if not account["runs"]:
        return ("The account was not changed: nexus has no " + harness + " program to run " + account["name"] +
                " with. Name it in driver-launch.json and restart nexus.")
    return None

def choose_account(ask):
    """{"account", "notice", "go_on"} for the account to go to, {"refused": why} or {} for the one it has."""
    ai, current, choice, accounts = ask["ai"], ask["current"], ask["choice"], ask["accounts"]
    if choice.startswith("+"):
        if choice not in STEPS:
            return {"refused": "The account was not changed: there is no account command " + choice[1:] + "."}
        if not accounts:
            return {"refused": "Link an account to " + ai + " in ais.json to switch accounts."}
        # Over the ones it could not go to.
        steps = [a for a in accounts if a["name"] == current or not _refused(ask, a)]
        names = [a["name"] for a in steps]
        if not names:
            return {"refused": _refused(ask, accounts[0])}
        to = (names.index(current) if current in names else 0) + STEPS[choice]
        choice = names[to % len(names) if WRAP else max(0, min(to, len(names) - 1))]
    if choice == current:
        return {}
    account = _named(accounts, choice)
    if account == None:
        return {"refused": "The account was not changed: " + choice + " is not one of " + ai + "'s accounts. Link it to " +
                           ai + " first: add it to " + ai + "'s \"accounts\" in ais.json and restart nexus."}
    why = _refused(ask, account)
    if why:
        return {"refused": why}
    return {"account": choice, "notice": "Switched to " + _shown(account), "go_on": GO_ON}

def _ask(choice, current = "work"):
    accounts = [
        {"name": "work", "label": "Work", "email": "ada@example.com", "harness": "claude", "runs": True},
        {"name": "home", "label": "", "email": "", "harness": "claude", "runs": True},
        {"name": "code", "label": "", "email": "", "harness": "codex", "runs": True},
        {"name": "code-2", "label": "", "email": "", "harness": "codex", "runs": True},
        {"name": "muse", "label": "", "email": "", "harness": "muse", "runs": False},
    ]
    return choose_account({"ai": "ada", "current": current, "choice": choice, "accounts": accounts})

def test_choose_account():
    cases = [
        ("home", "work", "home"),
        ("work", "work", None),
        ("+next", "work", "home"),
        ("+previous", "home", "work"),
        ("+next", "gone", "home"),
        ("+next", "code", "code-2"),    # two of one harness: each has a home of its own, with its sign-in
        ("+next", "code-2", "work"),    # past the one with no program
        ("+previous", "work", "code-2"),
        ("code-2", "code", "code-2"),
        ("code", "work", "code"),
        ("work", "code", "work"),
    ]
    for choice, current, want in cases:
        got = _ask(choice, current)
        if got.get("account") != want or "refused" in got:
            fail(repr((choice, current)) + ": " + repr(got))
    if _ask("work", "home")["notice"] != "Switched to ada@example.com (Work)" or _ask("home")["notice"] != "Switched to home":
        fail("the notice names the account as the person knows it")

def test_refused():
    for choice, current, word in [
        ("nobody", "work", "is not one of ada's accounts"),
        ("muse", "work", "no Muse program"),
        ("+sideways", "work", "no account command sideways"),
    ]:
        if word not in _ask(choice, current).get("refused", ""):
            fail("took " + choice)
    if "refused" not in choose_account({"ai": "ada", "current": "", "choice": "+next", "accounts": []}):
        fail("stepped through no accounts")
