"""The personal sign-in surface, its account actions and its keyboard interaction."""

def describe(window, state, config):
    raw_ui = state.get("ui")
    ui = raw_ui if type(raw_ui) == "dict" else {}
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
    raw_options = ui.get("accounts")
    options = raw_options if type(raw_options) == "list" else []
    names = [a["name"] for a in options]
    current = ui.get("current") or ""
    highlighted = ui.get("highlighted") or current
    signed_out = state.get("needs_sign_in", False)
    opened = state.get("account_picker_open", False)
    dismissed = ui.get("dismissed", False)
    visible = bool(options) and (opened or (signed_out and not dismissed))
    submit = "sign_in:" if config.get("sign_in_on_select", False) else "select:"
    enter = "sign_in:" if highlighted == current and signed_out else submit
    items = []
    if visible:
        # Signed out, the card is the /select picker itself: the same "Account" title and the same rows, each account
        # by its email (Glenn, 2026-12-03: "it's the same as \"/select\" innit"). There is no other sign-in card.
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

    # The native host validates the target of each primitive against the active server roster.
    bindings = {}
    if names:
        index = names.index(highlighted) if highlighted in names else 0
        chosen = highlighted if highlighted else names[index]
        confirm_prefix = "sign_in:" if chosen == current and signed_out else submit
        steps = {"next": 1, "previous": -1, "open": 0}
        raw_opening = config.get("account_picker_shortcuts")
        opening = raw_opening if type(raw_opening) == "dict" else {}
        def bind(chord, command):
            if command in steps:
                target = names[(index + (steps[command] if visible else 0)) % len(names)]
                bindings[chord] = ["account_action", "focus:" + target]
            elif command == "cancel":
                bindings[chord] = ["account_action", "dismiss"]
            elif command == "confirm":
                bindings[chord] = ["account_action", confirm_prefix + chosen]
        for chord, command in opening.items():
            bind(chord, command)
        if visible:
            raw_keys = config.get("account_picker_keys")
            picker_keys = raw_keys if type(raw_keys) == "dict" else {"ArrowUp": "previous", "ArrowDown": "next", "Enter": "confirm", "Escape": "cancel"}
            for chord, command in picker_keys.items():
                bind(chord, command)
        elif signed_out and not prompt_command:
            bindings["Enter"] = ["account_action", "reveal"]
    window["shortcuts"] = [b for b in window["shortcuts"] if b[1] != "account_picker" and b[0] not in bindings] + [[key] + action for key, action in bindings.items()]
    return window
