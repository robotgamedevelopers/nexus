"""/goal: its forms and what is said of a goal (v1.0.80 policy/rules/server/conversation.star "/goal" and goal_status;
docs/goals.md)."""

# How often a goal's text goes to an AI whose harness has no goals of its own.
REMIND_MINUTES = 5

HEADING = "**Active goal**"
KEPT_HEADING = "**Active goal** \u00b7 every five minutes"
NONE = "No active goal. Use `/goal <text>` to set one."

# "off" is no longer a form anyone is shown; it still clears.
CLEAR = ["clear", "off"]

def sets_goal(text):
    """Whether what was typed after /goal sets a goal: nothing typed asks for it, and a word of CLEAR clears it."""
    return text != "" and text not in CLEAR

def goal_command(ask):
    """{"set": the goal, "" to clear it} or {"say": what the conversation answers} for what was typed after /goal."""
    text = ask["text"]
    if not text:
        if not ask["goal"]:
            return {"say": NONE}
        return {"say": (KEPT_HEADING if ask["kept"] else HEADING) + "\n\n" + ask["goal"]}
    return {"set": text if sets_goal(text) else ""}

def remind_ms():
    return REMIND_MINUTES * 60 * 1000

def test_goal_command():
    for text, goal, kept, want in [
        ("", "", False, {"say": NONE}),
        ("", "win", False, {"say": "**Active goal**\n\nwin"}),
        ("", "win", True, {"say": KEPT_HEADING + "\n\nwin"}),
        ("win the match", "", False, {"set": "win the match"}),
        ("clear", "win", False, {"set": ""}),
        ("off", "win", True, {"set": ""}),
        ("Off", "", False, {"set": "Off"}),
        ("Clear", "", False, {"set": "Clear"}),
        ("clear the table", "", False, {"set": "clear the table"}),
    ]:
        if goal_command({"text": text, "goal": goal, "kept": kept}) != want:
            fail("goal_command(" + repr(text) + ")")
