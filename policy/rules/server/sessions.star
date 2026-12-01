"""Build a new conversation from the AI, driver defaults and optional source session."""

def new_session(state, config = {}):
    defaults = state["defaults"]
    result = {field: defaults[field] for field in ["account", "instance", "model", "effort"]}
    source = state["source"]
    if source != None:
        for field in ["account", "model", "effort"]:
            result[field] = source[field]
        if source["ai"] == state["ai"]:
            result["instance"] = source["instance"]
    roster = state["roster"]
    if roster != None:
        if roster.get("can_auto_account", False):
            if source != None and source["ai"] == state["ai"]:
                result["auto_account"] = source.get("auto_account", False)
            else:
                result["auto_account"] = config.get("auto_accounts", True)
        if source == None or (result["account"] and result["account"] not in roster["linked"]):
            mode = config.get("account_default", "preferred")
            if mode == "first":
                result["account"] = roster["linked"][0] if roster["linked"] else ""
            elif mode == "preferred":
                result["account"] = roster["preferred"]
            else:
                fail("account_default must be first or preferred")
        if result["instance"] not in roster["instances"]:
            result["instance"] = roster["instances"][0] if roster["instances"] else ""
    return result

# The causes on which Nexus cut an AI's work for its own reasons. The server tells the AI to go on after each one the
# policy names (Glenn, 2026-11-30: "We aim not to interrupt AIs, and when we do, ask them to please continue."):
# restart: the server stopped (cleanly or not) while the AI worked, a turn open or background work running;
# server_stop: a turn stopped because the limit was tightened (or admin taken away) under it;
# background_stopped: background work ended, with no turn open, because the limit was tightened under it;
# recovery: a broken session recovered while the AI was working.
# A stop the person made (Esc, /stop) is never one: it is never told to go on.
RESUME_CAUSES = ["restart", "server_stop", "background_stopped", "recovery"]

def resume_prompt(config = {}):
    """The words that tell an AI to go on: one wording for every harness, sent as a system prompt, as a wake is."""
    return config.get("resume", {}).get("prompt", "The session was interrupted. Please continue")

def resume(context, config = {}):
    """Whether an AI whose work was cut for `context["cause"]` is told to go on."""
    return context["cause"] in config.get("resume", {}).get("causes", RESUME_CAUSES)
