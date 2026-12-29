"""Which account a session goes to when the person picks one, and what is said (v1.0.80 src/sync/hub.cpp Hub::set and
policy/rules/server.star account_command)."""

# "+next" and "+previous": the step in the AI's accounts, in the order ais.json links them.
STEPS = {"+next": 1, "+previous": -1}
WRAP = True

# The choice that leaves the account to the server again: at a limit the session goes on on the AI's next one. No account
# can be called this.
AUTO = "!auto"
AUTO_NEEDS_TWO = "Link at least two subscription accounts for this AI’s driver in ais.json to use auto."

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
    """The account as the person knows it."""
    label = account["label"] or account["name"]
    return account["email"] + " (" + label + ")" if account["email"] else label

def _one_sign_in(ask, account):
    """The account whose sign-in the AI's home for this harness holds, when it holds one: the AI's own account, else the
    first linked."""
    if account["harness"] in SEVERAL_ACCOUNTS:
        return account["name"]
    same = [a["name"] for a in ask["accounts"] if a["harness"] == account["harness"]]
    return ask["own"] if ask["own"] in same else same[0]

def _refused(ask, account):
    """Why the session cannot go to a linked account; None when it can."""
    harness = NAMES.get(account["harness"], account["harness"])
    if not account["runs"]:
        return ("The account was not changed: nexus has no " + harness + " program to run " + account["name"] +
                " with. Name it in driver-launch.json and restart nexus.")
    signed_in = _one_sign_in(ask, account)
    if account["name"] != signed_in:
        return ("The account was not changed: " + ask["ai"] + " has one " + harness + " sign-in, for " + signed_in +
                ", and " + account["name"] + " needs one of its own.")
    return None

def choose_account(ask):
    """{"account", "notice", "go_on"} for the account to go to, {"refused": why} or {} for the one it has. With "auto" True the
    session changes accounts by itself from here on; without, it stays on the one named."""
    ai, current, choice, accounts = ask["ai"], ask["current"], ask["choice"], ask["accounts"]
    if choice == AUTO:
        pool = [a for a in accounts if a["subscription"]]
        if len(pool) < 2:
            return {"refused": AUTO_NEEDS_TWO}
        first = ([a for a in pool if a["name"] == current or not _refused(ask, a)] or pool)[0]["name"]
        return dict(choose_account(dict(ask, choice = first)), auto = True)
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

def _ask(choice, current = "work", own = "work"):
    accounts = [
        {"name": "work", "label": "Work", "email": "ada@example.com", "harness": "claude", "runs": True, "subscription": True},
        {"name": "home", "label": "", "email": "", "harness": "claude", "runs": True, "subscription": True},
        {"name": "code", "label": "", "email": "", "harness": "codex", "runs": True, "subscription": False},
        {"name": "code-2", "label": "", "email": "", "harness": "codex", "runs": True, "subscription": False},
        {"name": "muse", "label": "", "email": "", "harness": "muse", "runs": False, "subscription": True},
    ]
    return choose_account({"ai": "ada", "current": current, "own": own, "choice": choice, "accounts": accounts})

def test_choose_account():
    cases = [
        ("home", "work", "home"),
        ("work", "work", None),
        ("+next", "work", "home"),
        ("+previous", "home", "work"),
        ("+next", "gone", "home"),
        ("+next", "code", "work"),      # past the second Codex account and the one with no program
        ("+previous", "work", "code"),
        ("code", "work", "code"),
        ("work", "code", "work"),
    ]
    for choice, current, want in cases:
        got = _ask(choice, current)
        if got.get("account") != want or "refused" in got:
            fail(repr((choice, current)) + ": " + repr(got))
    if _ask("work", "home")["notice"] != "Switched to ada@example.com (Work)" or _ask("home")["notice"] != "Switched to home":
        fail("the notice names the account as the person knows it")

def test_auto():
    if _ask(AUTO, "home") != dict(_ask("work", "home"), auto = True) or _ask(AUTO, "work") != {"auto": True}:
        fail("auto goes to the first subscription and leaves the choice to the server")
    one = {"name": "work", "label": "", "email": "", "harness": "claude", "runs": True, "subscription": True}
    if choose_account({"ai": "ada", "current": "work", "own": "work", "choice": AUTO, "accounts": [one]}) != {"refused": AUTO_NEEDS_TWO}:
        fail("auto with one subscription")
    if "auto" in _ask("home"):
        fail("a named account is stayed on")

def test_refused():
    for choice, current, word in [
        ("nobody", "work", "is not one of ada's accounts"),
        ("muse", "work", "no Muse program"),
        ("code-2", "code", "one Codex sign-in, for code,"),
        ("code-2", "work", "one Codex sign-in, for code,"),
        ("+sideways", "work", "no account command sideways"),
    ]:
        if word not in _ask(choice, current).get("refused", ""):
            fail("took " + choice)
    if _ask("code-2", "work", own = "code-2").get("account") != "code-2" or "refused" not in _ask("code", "work", own = "code-2"):
        fail("the AI's own account is the one signed in")
    if "refused" not in choose_account({"ai": "ada", "current": "", "own": "", "choice": "+next", "accounts": []}):
        fail("stepped through no accounts")
