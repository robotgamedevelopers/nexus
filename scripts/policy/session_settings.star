"""What the person may set a session's model or effort to (v1.0.80 src/sync/hub.cpp Hub::set)."""

MAX_SETTING = 64

# The efforts a harness has, for the ones that name them all (v1.0.80 drivers/claude/src/driver.ts kEffortLevels).
EFFORTS = {"claude": ["low", "medium", "high", "xhigh", "max"]}

def setting_refused(name, text, harness = ""):
    """Why `text` is no value for the setting `name` ("model", "effort"), as the conversation says it; None when it is.
    An empty one is the harness's default."""
    if len(text) > MAX_SETTING or not all([c >= " " and c <= "~" for c in text.elems()]):
        return ("The " + name + " was not changed: a setting is at most " + str(MAX_SETTING) +
                " printable characters.")
    levels = EFFORTS.get(harness, []) if name == "effort" else []
    if text and levels and text not in levels:
        return ("The effort " + text + " is not a level " + harness[:1].upper() + harness[1:] +
                " has; the effort stays as it was. Choose one of " + ", ".join(levels) + ".")
    return None

def test_efforts():
    if setting_refused("effort", "high", "claude") != None or setting_refused("effort", "", "claude") != None:
        fail("refused an effort Claude has")
    if setting_refused("effort", "banana", "claude") == None:
        fail("took an effort Claude does not have")
    if setting_refused("effort", "minimal", "codex") != None or setting_refused("model", "banana", "claude") != None:
        fail("refused what only the harness can judge")

def test_setting_refused():
    for good in ["", "opus", "x" * MAX_SETTING, "gpt 5"]:
        if setting_refused("model", good) != None:
            fail("refused " + repr(good))
    for bad in ["x" * (MAX_SETTING + 1), "a\nb", "caf\u00e9"]:
        if setting_refused("effort", bad) != "The effort was not changed: a setting is at most 64 printable characters.":
            fail("took " + repr(bad))
