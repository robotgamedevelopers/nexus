"""What the person's keys do to the session the tab shows (v1.0.80 policy/rules/client/window.star prompt_key)."""

__exports__ = ("empty_enter",)

def empty_enter(key, busy, queued):
    """Enter on an empty prompt: "take_queue" gives the AI every queued prompt as one message; None sends nothing.

    Enter takes the queue only while the AI works; Command-Enter whenever something is queued. The server checks its
    open turn and its queue again when the take arrives."""
    if queued > 0 and (busy or key == "Command+Enter"):
        return "take_queue"
    return None

def test_empty_enter():
    cases = [
        ("Enter", True, 2, "take_queue"),
        ("Enter", True, 0, None),
        ("Enter", False, 2, None),
        ("Command+Enter", False, 1, "take_queue"),
        ("Command+Enter", True, 0, None),
    ]
    for key, busy, queued, want in cases:
        if empty_enter(key, busy, queued) != want:
            fail("empty_enter(" + repr(key) + ", " + repr(busy) + ", " + repr(queued) + ")")
