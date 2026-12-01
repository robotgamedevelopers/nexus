load("server/conversation.star", handle_event = "handle")
load("server/wall.star", "process_wall")
load("server/classify.star", "RULES", "message_id", "message_ids", "rule_of")

# The server supplies linked accounts in configuration order and current eligibility.
def decide(event, context, config):
    if event == "driver_message":
        # The message id of a driver's error, or of the server's report of a driver that failed (server/classify.star,
        # docs/policy.md): the server hands over the code and the cause, and shows or hides the failure by the id.
        return message_id(context["code"], context["cause"])
    if event == "driver_message_rule":
        # Which rule of server/classify.star classifies it, by its index, or -1: for the tests of the table.
        return rule_of(context["code"], context["cause"])
    if event == "driver_message_ids":
        # Every id driver_message can give, "unrecognized" last.
        return message_ids()
    if event == "driver_message_rules":
        # The rules themselves, in order: what the tests count.
        return RULES
    if event == "process_wall":
        # What every process this server starts may read and write (server/wall.star, docs/policy.md).
        return process_wall(context, config)
    if event == "long_turn_seconds":
        # A turn that runs this long wants the person when it ends (an attention mark and a notification); 0: never.
        return config.get("attention", {}).get("long_turn_seconds", 120)
    if event == "take_queue":
        # Enter on an empty prompt while the AI works with prompts queued (Glenn, 2026-11-30: "stop what you are doing
        # and read any queued up prompts that you aren't reading yet", and "just to wake up his primary session"): with
        # a turn open and something queued, every queued prompt, in order, joined by the join text, goes to the AI as
        # one message: into the running turn when its driver takes one there, else as the next turn's prompt, the turn
        # stopped first only when no child agent runs (docs/policy.md). None leaves the AI as it is: idle, or working
        # with nothing queued.
        if context["turn_open"] and context["queued"] > 0:
            return {"join": config.get("take_queue", {}).get("join", "\n\n")}
        return None
    if event == "model_after_limit":
        return config.get("fable_fallback_model", "opus")
    if event == "account_command":
        linked = context["linked"]
        current = context["current"]
        navigation = config.get("account_navigation", {})
        steps = navigation.get("steps", {"previous": -1, "next": 1})
        command = context["command"]
        if command not in steps:
            fail("No account command named " + command)
        step = steps[command]
        index = linked.index(current) if current in linked else 0
        if navigation.get("wrap", True):
            return linked[(index + step) % len(linked)]
        return linked[max(0, min(index + step, len(linked) - 1))]
    if event == "account_after_limit":
        linked = context["linked"]
        current = context["current"]
        start = linked.index(current) + 1 if current in linked else 0
        for account in linked[start:] + linked[:start]:
            if account in context["eligible"]:
                return account
        return None
    return None

def handle(event, state, config):
    return handle_event(event, state, config)
