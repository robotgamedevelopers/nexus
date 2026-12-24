"""Enter on an empty prompt while the AI works with prompts queued (v1.0.80 policy/rules/server.star take_queue)."""

__exports__ = ("take_queue",)

# Between two queued prompts given as one message.
JOIN = "\n\n"

def take_queue(context):
    """With a turn open and something queued, every queued prompt, in order, joined, goes to the AI as one message: into
    the running turn when its driver takes one there, else as the next turn's prompt, the turn stopped first only when no
    child agent runs. None leaves the AI as it is."""
    if context["turn_open"] and context["queued"] > 0:
        return {"join": JOIN}
    return None

def test_take_queue():
    if take_queue({"turn_open": True, "queued": 2}) != {"join": JOIN}:
        fail("a working AI with prompts queued is given them")
    if take_queue({"turn_open": True, "queued": 0}) != None or take_queue({"turn_open": False, "queued": 2}) != None:
        fail("idle, or with nothing queued, nothing is taken")
