load("server/conversation.star", handle_event = "handle")
load("server/wall.star", "process_wall")
load("server/fleet.star", "fleet", "ssh_target")
load("server/github.star", "github_call", "github_git", "github_release")
load("server/credentials.star", "credentials")
load("server/housekeeping.star", "housekeeping")
load("server/failures.star", "driver_failure", "driver_failure_ids")

# The server supplies linked accounts in configuration order and current eligibility.
def decide(event, context, config):
    if event == "driver_failure":
        return driver_failure(context)
    if event == "driver_failure_ids":
        return driver_failure_ids()
    if event == "process_wall":
        # What every process this server starts may read and write (server/wall.star, docs/policy.md).
        return process_wall(context, config)
    if event == "ssh_target":
        # Where nexus_ssh reaches for a fleet name, from the inventory and the tailnet (server/fleet.star).
        return ssh_target(context, config)
    if event == "fleet":
        # nexus_fleet's read verbs: machines, host, tailnet, rented (server/fleet.star).
        return fleet(context, config)
    if event == "github_call":
        # nexus_github: which gh calls an AI may make, on which repository, and whether each writes (server/github.star).
        return github_call(context)
    if event == "github_release":
        # A release through the repository's own release tool (server/github.star).
        return github_release(context)
    if event == "github_git":
        # What git-connect's clone, fetch or push reaches (server/github.star).
        return github_git(context, config)
    if event == "credentials":
        # Which GitHub login and ssh key an AI's call runs on, and whether it may run (server/credentials.star,
        # nexus-config/credentials.json, docs/policy.md "Credentials"); or, with op "show", what each AI is given.
        return credentials(context, config)
    if event == "housekeeping":
        # What nexus cleans by itself, where and when (server/housekeeping.star, docs/housekeeping.md).
        return housekeeping(context, config)
    if event == "long_turn_seconds":
        # A turn that runs this long wants the person when it ends (an attention mark and a notification); 0: never.
        return config.get("attention", {}).get("long_turn_seconds", 120)
    if event == "credits_reuse_seconds":
        # How long what is known of an account's credits is used again without asking, so that scrubbing back to an
        # account shows its state at once (docs/accounts.md, "Credits at a switch"). A lookup still runs at most once
        # per account per five minutes whatever this says.
        return config.get("credits", {}).get("reuse_seconds", 300)
    if event == "server_limits":
        # The server's timers and limits (docs/policy.md, "Server timers and limits"): the keys config.json
        # "server_limits" names, and only those; the server checks each name and range, and refuses a bad one whole.
        return config.get("server_limits", {})
    if event == "harness_updates":
        # How often the server checks each harness an AI uses for a newer version (0: never on a timer; a start refused
        # for a version too old still checks once), and the harnesses pinned to the version they have, never updated
        # (docs/harness-updates.md).
        updates = config.get("harness_updates", {})
        return {"every_seconds": updates.get("every_seconds", 86400), "pins": updates.get("pins", {})}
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
    if event == "merge":
        # /merge (docs/merge.md): the per-harness ranking of models and efforts that picks the merged session's
        # highest, and how many bytes of merged transcript the one summary pass is given.
        merge = config.get("merge", {})
        return {"ranking": merge.get("ranking", {}), "input_bytes": merge.get("input_bytes", 480000)}
    if event == "model_after_limit":
        return config.get("fable_fallback_model", "opus")
    if event == "switch_model_after_limit":
        # Out of Fable on Claude, the session goes on on model_after_limit's model by itself, with a notice and a
        # notification (Glenn, 2026-12-02: "If you are out of fable on Claude, please automatically switch to opus."
        # and "(and put up a notification)"). False offers the person the choice instead.
        return config.get("fable_fallback_auto", True)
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
