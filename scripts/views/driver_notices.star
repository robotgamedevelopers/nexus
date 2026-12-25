"""Words for what a conversation says about its own driver.

The engine calls prompt_kept_notice when the person's prompt could not go because no driver
could start (app/drivers/sessions.cpp, say_start_refused), and puts the answer into the conversation.
"""

def prompt_kept_notice(reason):
    reason = reason.strip()
    if reason and reason[-1] not in ".!?":
        reason += "."
    return ("Not sent yet: the driver could not start. " + reason).strip() + (
        " Your prompt is kept in the queue and goes when the driver starts; your next prompt tries again.")

def test_prompt_kept_notice():
    said = prompt_kept_notice("wall refused: a directory")
    if said != ("Not sent yet: the driver could not start. wall refused: a directory. Your prompt is kept in " +
                "the queue and goes when the driver starts; your next prompt tries again."):
        fail("kept notice: " + said)
    if ".." in prompt_kept_notice("It ended."):
        fail("a reason that ends its own sentence gets no second stop")
    if "  " in prompt_kept_notice(""):
        fail("no reason: one space")
