"""The system notifications: a session that wants the person while no window looks at it (v1.0.80 docs/ui-configuration.md,
"Attention: notifications"). Which session is the server's to say (app/sync/attention.h); here are the settings and the
words. An edit here or in the layer is live at the next one."""

load("scripts/views/window_config.star", "client_config")
load("scripts/views/window_words.star", "say")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

def settings(layer = {}):
    config = client_config(layer)
    flags = config["ui_flags"]
    return {
        "enabled": flags["notifications"],
        # The system's own sound with each.
        "sound": flags["notification_sound"],
        # A banner and the sound while nexus is the active app too.
        "when_active": flags["notification_when_active"],
        # AIs that never notify.
        "quiet_ais": config.get("notification_quiet_ais", []),
        # An AI has at most one in this long.
        "interval_seconds": config["ui_style"]["notification_interval_seconds"],
    }

def notice(reason, ai, text, layer = {}):
    """{"title", "body"} of one: `reason` is "question", "finished" or "failed"; `text` the AI's own last line, or the
    failure's plain sentence, and empty when it has none."""
    config = client_config(layer)
    name = ai[:1].upper() + ai[1:]
    return {
        "title": say(config, "notification_" + reason + "_title", ai = name),
        "body": text or say(config, "notification_" + reason + "_body", ai = name),
    }

def test_settings():
    if settings() != {"enabled": True, "sound": True, "when_active": True, "quiet_ais": [], "interval_seconds": 60}:
        fail("v1's own: " + str(settings()))
    mine = settings({"ui_flags": {"notifications": False}, "notification_quiet_ais": ["ada"]})
    if mine["enabled"] or not mine["sound"] or mine["quiet_ais"] != ["ada"]:
        fail("the layer changes one and keeps the rest: " + str(mine))

def test_notice():
    for reason, text, want in [
        ("question", "Which one?", {"title": "Ada has a question", "body": "Which one?"}),
        ("question", "", {"title": "Ada has a question", "body": "Ada asked you something."}),
        ("finished", "", {"title": "Ada finished", "body": "Ada finished a long turn."}),
        ("failed", "", {"title": "Ada needs you", "body": "Ada ran into a problem."}),
        ("failed", "Ada switched to Opus.", {"title": "Ada needs you", "body": "Ada switched to Opus."}),
    ]:
        if notice(reason, "ada", text) != want:
            fail(str(notice(reason, "ada", text)))
