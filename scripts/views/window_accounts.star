"""The accounts of an AI in the window: the account card over the transcript, its rows and its keys.

window_rules.star calls describe_accounts over the window answer it built, before the prompt's own keys. v1.0.80:
policy/rules/client/accounts.star.
"""

load("scripts/views/window_config.star", "ACCOUNT_PICKER_KEYS")
load("scripts/views/window_sounds.star", sound_event = "event")

def open_picker(kind):
    """The actions that open the picker `kind`, "model", "effort", "load" or "account" (window_pickers.star), with none open."""
    return [{"do": "picker_open", "kind": kind}] + sound_event("dialog_shown")

def usable(account):
    """Whether it is an account a person can pick: not the automatic mode, not a command (src/account_menu.h pickable)."""
    name = account["name"]
    return name != "" and name != "auto" and not name.startswith("+")

def shown_as(account):
    """The name a person knows an account by: its email, else its label, else its name."""
    return account.get("email") or account.get("label") or account["name"]

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

def describe_accounts(window, state, config):
    ui = state.get("ui", {})
    if state["tab"] != "ai":
        return window

    appearance = {
        "side_extension": 20,
        "row_height": 1.45,
        "row_gap": 0.15,
        "heading_gap": 0.8,
        "selected_fill": "#86c5ff",
        "selected_ink": "#ffffff",
        "email_weight": 700,
    }
    appearance.update(window["message_card"])
    window["message_card"] = appearance

    prompt_command = window["prompt_command"]
    options = ui.get("accounts", [])
    names = [a["name"] for a in options]
    current = ui.get("current", "")
    highlighted = ui.get("highlighted", current)
    if names and highlighted not in names:
        highlighted = names[0]   # the row the arrows count from is the one that is lit, and the one Enter takes
    signed_out = state.get("needs_sign_in", False)
    opened = state.get("account_picker_open", False)
    dismissed = ui.get("dismissed", False)
    visible = bool(options) and (opened or (signed_out and not dismissed))
    submit = "sign_in:" if config.get("sign_in_on_select", False) else "select:"
    enter = "sign_in:" if highlighted == current and signed_out else submit
    items = []
    if visible:
        # Signed out, the card is the /account picker itself: the same title and the same rows, each account by its email.
        if signed_out:
            items.append({"text": window["ui_text"].get("account_title", "Account")})
        for account in options:
            name = account["name"]
            action = "sign_in:" if signed_out and name == current else submit
            items.append({"text": account["label"], "action": action + name, "selected": name == highlighted})
        window["panels"] = ["transcript", "account", "prompt"] if state["prompt_open"] else ["transcript", "account"]
    elif signed_out and dismissed and state["prompt_open"]:
        window["panels"] = ["transcript", "prompt"]
    window["account_items"] = items

    bindings = {}
    if names:
        index = names.index(highlighted) if highlighted in names else 0
        steps = {"next": 1, "previous": -1, "open": 0}
        opening = config.get("account_picker_shortcuts", {})
        def bind(chord, command):
            if command in steps:
                target = names[(index + (steps[command] if visible else 0)) % len(names)]
                bindings[chord] = ["account_action", "focus:" + target]
            elif command == "cancel":
                bindings[chord] = ["account_action", "dismiss"]
            elif command == "confirm":
                bindings[chord] = ["account_action", enter + highlighted]
        for chord, command in opening.items():
            bind(chord, command)
        if visible:
            for chord, command in config.get("account_picker_keys", ACCOUNT_PICKER_KEYS).items():
                bind(chord, command)
        elif signed_out and not prompt_command:
            bindings["Enter"] = ["account_action", "reveal"]
    window["shortcuts"] = [b for b in window["shortcuts"] if b[1] != "account_picker" and b[0] not in bindings] + [[key] + action for key, action in bindings.items()]
    return window

def test_enter_takes_the_row_that_is_lit():
    accounts = [{"name": "a", "label": "Work"}, {"name": "b", "label": "Home"}]
    for highlighted, lit, below in [("b", "b", "a"), ("gone", "a", "b"), ("", "a", "b")]:
        window = {"message_card": {}, "prompt_command": None, "ui_text": {}, "panels": [], "shortcuts": []}
        state = {"tab": "ai", "prompt_open": True, "account_picker_open": True, "ui": {"accounts": accounts, "current": "b", "highlighted": highlighted}}
        said = describe_accounts(window, state, {"account_picker_keys": {"Enter": "confirm", "ArrowDown": "next"}})
        rows = [item["action"] for item in said["account_items"] if item["selected"]]
        if rows != ["select:" + lit] or said["shortcuts"] != [["Enter", "account_action", "select:" + lit], ["ArrowDown", "account_action", "focus:" + below]]:
            fail("with %s: %s, %s" % (highlighted, rows, said["shortcuts"]))
