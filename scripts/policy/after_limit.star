"""What the person is offered when Claude's model is at its limit (v1.0.80 policy/rules/server.star account_after_limit
and model_after_limit). The words of the offer are the window's (scripts/views/window_rules.star)."""

# v1's fable_fallback_model.
FALLBACK_MODEL = "opus"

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
