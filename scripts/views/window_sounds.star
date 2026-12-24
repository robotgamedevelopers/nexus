"""What the window sounds like: which cue plays when, and what each cue is (docs/ui-spec/09-sound.md; v1.0.80
src/view.cpp, src/frame_host.cpp and src/main.cpp, wherever they play a cue).

The engine calls event(name, layer) when something happens in the window (app/window/sound_events.h names them all),
cue(name, layer) for the shape of a cue an action names, and quiet_command(text) for a line typed at the prompt. Nothing
is kept between calls: an edit here, or of the layer's `sounds`, is heard on the next press.
"""

load("scripts/views/theme.star", "V1_LAYER_DEFAULTS", "cue_parts", "merged_sounds")

# Every event and the cue it plays, a name of `sounds`; "" for none. Each happens once, on the press, never on a key's
# repeat, and never when nothing changed.
EVENT_CUES = {
    # The overlay.
    "launched": "startup",                  # its window made and its hotkey registered
    "overlay_shown": "open",
    "overlay_hidden": "close",

    # The prompt.
    "nudged": "nudge",                      # an empty Enter, and a full send: its one sound
    "prompt_held": "hold",                  # Enter on text joined the held bubble (silent as shipped)
    "prompt_sent": "send",                  # a send that goes, and /goal with its text; never a refused one
    "prompt_shown": "send",                 # a prompt from another device shows in the transcript
    "prompt_cleared": "discard",

    # Tabs and sessions.
    "tab_selected": "tab",
    "tab_closed": "session_close",
    "session_closed": "session_close",      # with no question asked
    "session_created": "session_new",
    "account_signed_in": "ready",
    "copied": "copy",

    # Questions, dialogs and their rows.
    "question_shown": "modal_open",         # "Archive <session name>?"
    "question_accepted": "select",
    "modal_accepted": "confirm",
    "modal_cancelled": "cancel",
    "dialog_shown": "dialog",
    "dialog_moved": "step",

    # The menus under an AI's tab.
    "session_menu_opened": "session_menu_open",
    "session_menu_moved": "step",
    "session_picked": "confirm",
    "session_menu_dismissed": "menu_close", # silent as shipped
    "account_menu_opened": "menu_open",     # silent as shipped
    "account_menu_moved": "step",
    "account_picked": "confirm",
}

def event(name, layer = {}):
    """The actions for what happened: [{"do": "sound", "cue": name}], or [] for an event with no sound."""
    slot = EVENT_CUES.get(name, "")
    return [{"do": "sound", "cue": slot}] if slot else []

def cue(name, layer = {}):
    """The cue `name` of the shipped sounds under the layer's: {"parts": [...]}, or {"error": why}."""
    return cue_parts(merged_sounds(layer), name)

# /quiet and /loud (v1.0.80 policy/rules/client/window.star prompt_key, _COMMAND_PROBLEMS).
QUIET_COMMANDS = {"/quiet": True, "/quiet on": True, "/quiet off": False, "/loud": False}
QUIET_USAGE = {
    "/quiet": "/quiet takes nothing after it: /quiet mutes sounds and /loud turns them back on.",
    "/loud": "/loud takes nothing after it: it turns sounds back on.",
}
QUIET_NO_CONVERSATION = "Select a connected AI conversation to change its sound."

def quiet_command(text):
    """None when `text` is no sound command; {"quiet": True or False} for one; {"refused": words} for one misused."""
    words = text.split()
    line = " ".join(words)
    if line in QUIET_COMMANDS:
        return {"quiet": QUIET_COMMANDS[line], "no_conversation": QUIET_NO_CONVERSATION}
    if words and words[0] in QUIET_USAGE:
        return {"refused": QUIET_USAGE[words[0]]}
    return None

def test_every_event_has_a_known_cue():
    # copy is v1's own default, and the two menus' cues are silent until a layer gives them a shape.
    known = list(V1_LAYER_DEFAULTS["sounds"].keys()) + ["copy", "menu_open", "menu_close"]
    for name, slot in EVENT_CUES.items():
        if slot not in known:
            fail(name + " plays " + slot + ", which is no cue")
        got = cue(slot)
        if "parts" not in got:
            fail(slot + ": " + got["error"])
    if event("tab_selected") != [{"do": "sound", "cue": "tab"}] or event("no_such_event") != []:
        fail("an event is one sound, an unknown one none")

def test_cues_read_as_v1():
    if cue("tab") != cue("select") or cue("tab")["parts"][0]["from_hz"] != 710:
        fail("sounds.tab names select: the same sound")
    if len(cue("session_close")["parts"]) != 2 or cue("menu_open") != {"parts": []}:
        fail("a cue of two parts has both, and one with no entry is silent")
    layer = {"sounds": {"select": {"gain": 0.2}, "send": "chick", "menu_open": "step"}}
    if cue("tab", layer)["parts"][0]["gain"] != 0.2 or cue("tab", layer)["parts"][0]["to_hz"] != 510:
        fail("the layer changes one field and keeps the rest")
    if cue("send", layer) != cue("chick") or cue("menu_open", layer) != cue("step"):
        fail("a cue may be another's name")
    if "error" not in cue("tab", {"sounds": {"tab": "ding"}}):
        fail("a name of nothing is refused")

def test_quiet_command():
    for text, want in [("/quiet", True), (" /quiet  on ", True), ("/quiet off", False), ("/loud\n", False)]:
        if quiet_command(text)["quiet"] != want:
            fail("wrong quiet for " + repr(text))
    if "refused" not in quiet_command("/quiet please") or "refused" not in quiet_command("/loud now"):
        fail("words after a sound command are refused")
    for text in ["", "/quietly", "quiet", "say /quiet"]:
        if quiet_command(text) != None:
            fail("not a sound command: " + repr(text))
