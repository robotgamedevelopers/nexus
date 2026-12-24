"""What the person may set a session's model or effort to (v1.0.80 src/sync/hub.cpp Hub::set)."""

__exports__ = ("setting_refused",)

MAX_SETTING = 64

def setting_refused(name, text):
    """Why `text` is no value for the setting `name` ("model", "effort"), as the conversation says it; None when it is.
    An empty one is the harness's default."""
    if len(text) <= MAX_SETTING and all([c >= " " and c <= "~" for c in text.elems()]):
        return None
    return ("The " + name + " was not changed: a setting is at most " + str(MAX_SETTING) +
            " printable characters.")

def test_setting_refused():
    for good in ["", "opus", "x" * MAX_SETTING, "gpt 5"]:
        if setting_refused("model", good) != None:
            fail("refused " + repr(good))
    for bad in ["x" * (MAX_SETTING + 1), "a\nb", "caf\u00e9"]:
        if setting_refused("effort", bad) != "The effort was not changed: a setting is at most 64 printable characters.":
            fail("took " + repr(bad))
