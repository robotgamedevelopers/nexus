"""The overlay: the desktop window that the hotkey shows over everything and hides again.

The engine (app/engine/window_overlay.cpp) asks settings(layer) once for each version of the settings layer and of the
scripts, and gives the answer to the program that owns the window (core/window/overlay.h). An edit here or in the layer
is live at once: the next press uses it, and a changed hotkey is taken there and then. An answer it cannot use leaves the
last good one.

What hides the overlay besides (the keyboard lost, the app switcher, Command-Q) is v1's rule and not a setting. Escape is
the window's key: window_rules.star event, and lock_key here for the lock screen. Its sounds are window_sounds.star's.
"""

load("scripts/views/window_config.star", "client_config", "normal_chord", "ui_keys")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

# How long a shown overlay may be without the keyboard before it is hidden rather than cover other apps.
KEY_CHECK_SECONDS = 0.5

def settings(layer = {}):
    config = client_config(layer)
    style = config["ui_style"]
    flags = config["ui_flags"]
    return {
        "hotkey_code": config["overlay_hotkey"]["code"],
        "hotkey_modifiers": config["overlay_hotkey"]["modifiers"],
        # The hotkey's zoom and fade: 0 seconds is at once; the size, as a fraction, a show starts and a hide ends at.
        "show_seconds": style["overlay_show_seconds"],
        "hide_seconds": style["overlay_hide_seconds"],
        "scale_from": style["overlay_scale_from"],
        "key_check_seconds": KEY_CHECK_SECONDS,
        # Take back a keyboard lost without the person's doing.
        "protect_focus": flags["protect_overlay_focus"],
        # Hurry the window while it is in front.
        "foreground_priority": flags["foreground_priority"],
        # No Dock icon.
        "accessory": flags["overlay_accessory"],
        # A launcher of these bundle ids opening over the overlay hides it.
        "hide_when_apps_open": config["hide_when_apps_open"],
    }

def lock_key(chord, layer = {}, platform = "macos"):
    """Whether a key on the lock screen hides the overlay, as it does on the window."""
    return chord == normal_chord(ui_keys(client_config(layer), platform).get("dismiss", ""), platform)

def test_settings_follow_the_layer():
    shipped = settings()
    if [shipped[k] for k in ["show_seconds", "hide_seconds", "scale_from", "protect_focus", "accessory"]] != [0.12, 0.12, 0.98, True, True]:
        fail("the shipped overlay is v1's: " + str(shipped))
    if (shipped["hotkey_modifiers"], shipped["hotkey_code"]) != ("Command", "Backquote"):
        fail("the shipped hotkey is Command-backtick")
    mine = settings({"ui_style": {"overlay_show_seconds": 0}, "hide_when_apps_open": ["com.example.Launcher"]})
    if mine["show_seconds"] != 0 or mine["hide_seconds"] != 0.12 or mine["hide_when_apps_open"] != ["com.example.Launcher"]:
        fail("the layer changes one setting and keeps the rest: " + str(mine))

def test_lock_key():
    layer = {"ui_keys": {"dismiss": "F1"}}
    if not lock_key("F1", layer) or lock_key("Escape", layer) or lock_key("A", layer):
        fail("the lock screen's key is the window's own")
