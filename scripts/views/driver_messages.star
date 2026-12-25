"""Words for a driver's failure the person is told of, in the AI's conversation.

nexus tells few of them (app/drivers/driver_messages.h, as v1.0.80): what answers something the
person asked for, and tools that did not load. The rest go to the log, and a broken session shows
its cursor red. The engine calls failure_notice with the message's id, the AI, its harness and the
cause as a sentence. What it answers is shown; the technical text comes after it, one click away.
An empty answer shows the technical text alone.
"""

# {AI} is the AI's name with a capital, {ai} as it is written; {harness} its harness; {cause} the cause.
MESSAGES = {
    "conversation_not_resumed": "{AI}'s {harness} couldn't find the earlier conversation, so it carries on in a fresh one.",
    "model_unavailable": "{AI}'s {harness} doesn't offer that model, so it keeps the one it had. /model lists the choices.",
    "effort_unavailable": "{AI}'s {harness} doesn't offer that effort level, so it keeps the one it had. /effort lists the choices.",
    "setting_refused": "{harness} didn't recognise that setting, so {AI} keeps the one it had.",
    "image_not_seen": "{AI} couldn't see a pasted image as a picture and got its file path instead. Details says why.",
    "toolbox_failed": "{AI}'s tools are unavailable. {cause}",
}
UNRECOGNIZED = "{AI}'s {harness} reported a problem."

def _capital(text):
    return text[:1].upper() + text[1:]

def failure_notice(failure):
    text = MESSAGES.get(failure["id"], UNRECOGNIZED)
    text = text.replace("{AI}", _capital(failure["ai"])).replace("{ai}", failure["ai"])
    text = text.replace("{harness}", _capital(failure["harness"])).replace("{cause}", failure.get("cause", ""))
    return _capital(text)

def test_failure_notice():
    facts = {"id": "model_unavailable", "ai": "emma", "harness": "claude", "cause": "No such model."}
    if failure_notice(facts) != "Emma's Claude doesn't offer that model, so it keeps the one it had. /model lists the choices.":
        fail("model: " + failure_notice(facts))
    facts["id"] = "setting_refused"
    if failure_notice(facts) != "Claude didn't recognise that setting, so Emma keeps the one it had.":
        fail("setting: " + failure_notice(facts))
    facts["id"] = "toolbox_failed"
    if failure_notice(facts) != "Emma's tools are unavailable. No such model.":
        fail("tools: " + failure_notice(facts))
    facts["id"] = "a_new_one"
    if failure_notice(facts) != "Emma's Claude reported a problem.":
        fail("unknown: " + failure_notice(facts))
