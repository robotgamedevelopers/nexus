"""What the person is offered when Claude's model is at its limit (v1.0.80 policy/rules/server.star account_after_limit
and model_after_limit). The words of the offer are the window's (scripts/views/window_rules.star)."""

# v1's fable_fallback_model.
FALLBACK_MODEL = "opus"

# v1's fable_fallback_auto: out of Fable, the session goes on on FALLBACK_MODEL by itself, with a line in it and a mark for
# the person (Glenn, 2026-12-02). False leaves it to the person, who is offered the same.
FALLBACK_AUTO = True

def account_after_limit(context):
    """The next linked account after the current one that may take the work: signed in, not out, not at this limit."""
    linked = context["linked"]
    current = context["current"]
    start = linked.index(current) + 1 if current in linked else 0
    for account in linked[start:] + linked[:start]:
        if account in context["eligible"]:
            return account
    return None

def model_after_limit(context):
    """Another model on the same account; None offers none."""
    return FALLBACK_MODEL

def switch_model_after_limit(context):
    """Whether the server takes model_after_limit's model by itself."""
    return FALLBACK_AUTO

def left_to_person(context):
    """The line a session gets, once, when the choice of another model is the person's: nothing goes until then."""
    return "Claude's model is at its limit on this account. Choose another with /model to go on."

SWITCHED = "Switched to "

def switched_to_account(context):
    """The line a session gets when the server moved it (v1 Hub::switchNotice), after the number of characters that stand
    in front in it: the account's email, when it has one."""
    email, label = context["email"], context["label"]
    text = SWITCHED + email + " (" + label + ")" if email else SWITCHED + label
    return str(len(SWITCHED + email)) + "\n" + text

def switched_to_model(context):
    """The same for a model (v1 Hub::switchModelAfterLimit)."""
    was = context["was"]
    return str(len(SWITCHED)) + "\n" + SWITCHED + named(context["model"]) + ". Out of " + (named(was) if was else "Fable") + " credits"

def switched_mark(context):
    """What the person is told of it when no window shows the session."""
    return named(context["ai"]) + " " + switched_to_model(context).split("\n")[1].replace("Switched", "switched", 1)

def named(word):
    return word[:1].upper() + word[1:]

def test_switched():
    at = {"ai": "ada", "model": "opus", "was": "fable", "email": "a@example.test", "label": "Work"}
    if switched_to_model(at) != "12\nSwitched to Opus. Out of Fable credits":
        fail(switched_to_model(at))
    if switched_mark(at) != "Ada switched to Opus. Out of Fable credits":
        fail(switched_mark(at))
    if switched_to_account(at) != "26\nSwitched to a@example.test (Work)":
        fail(switched_to_account(at))
    if switched_to_account({"email": "", "label": "work"}) != "12\nSwitched to work":
        fail("no email")
    if "Out of Fable" not in switched_to_model({"model": "opus", "was": ""}):
        fail("Claude's own default is Fable")

def test_account_after_limit():
    def after(current, eligible):
        return account_after_limit({"current": current, "linked": ["a", "b", "c"], "eligible": eligible})
    if after("b", ["a", "c"]) != "c" or after("c", ["a", "b"]) != "a" or after("a", ["c"]) != "c":
        fail("not the next in link order, around the end")
    if after("gone", ["b"]) != "b" or after("a", []) != None:
        fail("an account that is not linked, or none to offer")

def test_model_after_limit():
    if model_after_limit({"ai": "ada", "account": "a", "model": "fable"}) != "opus":
        fail("v1 falls back to opus")
