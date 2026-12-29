"""What a session goes on on after a limit (v1.0.80 policy/rules/server.star account_after_limit, model_after_limit and
switch_model_after_limit), and the one line it says of it (src/sync/hub.cpp switchNotice, switchModelAfterLimit)."""

# v1's fable_fallback_auto and fable_fallback_model: out of Fable, the session goes on on FALLBACK_MODEL by itself.
FALLBACK_AUTO = True
FALLBACK_MODEL = "opus"

def account_after_limit(context):
    """The next linked account after the current one that may take the work, round the end; "" for none."""
    linked, current = context["linked"], context["current"]
    start = linked.index(current) + 1 if current in linked else 0
    for account in linked[start:] + linked[:start]:
        if account in context["eligible"]:
            return account
    return ""

def model_after_limit(context):
    """The model to go on with on the same account; "" for none."""
    return FALLBACK_MODEL if FALLBACK_AUTO and context["model"] != FALLBACK_MODEL else ""

def switched_to_account(context):
    """As the person's own switch says it (account_choice.star)."""
    label = context["label"] or context["name"]
    return "Switched to " + (context["email"] + " (" + label + ")" if context["email"] else label)

def switched_to_model(context):
    return "Switched to " + _named(context["model"]) + ". Out of " + _named(context["was"] or "fable") + " credits"

def switched_model_notice(context):
    """What the system notification says of it, where no window shows the session (src/sync/hub.cpp switchModelAfterLimit)."""
    return _named(context["ai"]) + " switched to " + _named(context["model"]) + ". Out of " + _named(context["was"] or "fable") + " credits"

def _named(word):
    return word[:1].upper() + word[1:]

def test_account_after_limit():
    def after(current, eligible):
        return account_after_limit({"current": current, "linked": ["a", "b", "c"], "eligible": eligible})
    if after("b", ["a", "c"]) != "c" or after("c", ["a", "b"]) != "a" or after("a", ["c"]) != "c":
        fail("not the next in link order, round the end")
    if after("gone", ["b"]) != "b" or after("a", []) != "":
        fail("an account that is not linked, or none to go to")

def test_model_after_limit():
    if model_after_limit({"model": "fable"}) != "opus" or model_after_limit({"model": ""}) != "opus":
        fail("v1 falls back to opus")
    if model_after_limit({"model": "opus"}) != "":
        fail("the model that is out is no way out")

def test_words():
    if switched_to_account({"name": "work", "email": "a@example.com", "label": "Work"}) != "Switched to a@example.com (Work)":
        fail("an account with an email")
    if switched_to_account({"name": "work", "email": "", "label": ""}) != "Switched to work":
        fail("an account with none")
    for was in ["fable", ""]:
        if switched_to_model({"model": "opus", "was": was}) != "Switched to Opus. Out of Fable credits":
            fail("a model")
    if switched_model_notice({"ai": "ada", "model": "opus", "was": ""}) != "Ada switched to Opus. Out of Fable credits":
        fail("the notification of it")
