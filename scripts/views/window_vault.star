"""The vault's own pages (/secrets): the names an AI's vault holds, one entry of it, and what stood in the way.

v1.0.80: src/frame_host.cpp LinkSecrets (openVault to showing), src/view.cpp secretDialog. `/secrets` lists the names, Up
and Down light one and Return or a press opens it; `/secrets NAME` opens one at once; `/secrets set NAME` asks for its
value, on the same card as any secret (window_cards.star). An entry shows as dots, and as itself only while its pill is
pressed. Escape or a press outside closes any of them, and so does another tab or account in front.

`state["secrets"]["vault"]` is the open page: {"page", "account", "name", "why", "names", "lit"}, null for none. A value is
never in it: the pill reads it itself (app/window_prax/elements/card.h secret_held).
"""

load("scripts/views/window_cards.star", "pill", "plain_card", "rows_card", "vault_typed_line")
load("scripts/views/window_config.star", "client_config", "normal_chord", "ui_keys")
load("scripts/views/window_pickers.star", "row_heading", "rows_selector")
load("scripts/views/window_rules.star", "modals", "picker_state", "window_answer")
load("scripts/views/window_sounds.star", sound_event = "event")
load("scripts/views/window_words.star", "fill")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

VAULT = "vault"

typed_line = vault_typed_line

def _page(state):
    return state.get("secrets", {}).get("vault") if state.get("modal", {}).get("open") == VAULT else None

def view(state, layer = {}):
    """The open page's card, as a list of one node; [] for none."""
    page = _page(state)
    if not page:
        return []
    config = client_config(layer)
    text = config["ui_text"]
    declared = modals(config)
    words = {
        "account": page["account"],
        "what": page["name"] or text["vault_title"],
        "why": text[page["why"]] if page["why"] else "",
    }
    title = fill(declared["vault"]["title"], **words)
    if page["page"] == "names" and page["names"]:
        message = window_answer(picker_state(state), config)["message_card"]
        rows = [{"id": name, "text": name, "selected": name == page["lit"]} for name in page["names"]]
        return [rows_card(config, VAULT, state["window"], message, rows_selector(config, message, "vault_names", [row_heading(title)], rows))]
    if page["page"] == "read":
        return [plain_card(config, VAULT, fill(declared["vault_entry"]["title"], **words), [], pill(config, "secret_held", "vault-value"))]
    return [plain_card(config, VAULT, title, [fill(line, **words) for line in declared["vault"]["lines"]])]

def _open(name):
    return sound_event("modal_accepted") + [{"do": "vault_open", "action": "show", "name": name}]

def event(state, event, layer = {}):
    """The actions of an input while a page is open: every one is the page's, and what it has no use for does nothing."""
    page = _page(state)
    if not page:
        return []
    if event["kind"] == "card_outside":
        return [{"do": "card_dismiss"}]
    names = page["names"] if page["page"] == "names" else []
    if event["kind"] == "row_picked" and event["row"] in names:
        return _open(event["row"])
    if event["kind"] != "key" or event["repeat"]:
        return [{"do": "none"}]
    platform = state["window"].get("platform", "macos")
    keys = ui_keys(client_config(layer), platform)
    def own(name):
        chord = normal_chord(keys.get(name, ""), platform)
        return chord != "" and chord == event["chord"]
    if own("dismiss"):
        return [{"do": "card_dismiss"}] + sound_event("modal_cancelled")
    if names:
        at = names.index(page["lit"]) if page["lit"] in names else 0
        if own("confirm"):
            return _open(names[at])
        for name, by in [("previous", -1), ("next", 1)]:
            if own(name):
                return [{"do": "vault_point", "name": names[(at + by) % len(names)]}]
    return [{"do": "none"}]

def _state(page, **more):
    vault = {"page": page, "account": "acct-a", "name": "", "why": "", "names": [], "lit": ""}
    vault.update(more)
    return {
        "window": {"width": 1000, "height": 780, "platform": "linux"},
        "lock": {"locked": False},
        "tabs": {"tabs": [{"id": "1", "kind": "ai", "ai": "ada", "title": "ada"}], "selected": "1"},
        "session": {"id": "7"},
        "modal": {"open": VAULT},
        "secrets": {"ask": None, "vault": vault},
    }

def _texts(card):
    return [c.get("text", c["kind"]) for c in card["children"]]

def test_the_pages_say_what_v1_says():
    for state, want in [
        (_state("waiting"), ["acct-a: Secrets"]),
        (_state("names", why = "vault_empty"), ["acct-a: Secrets", "No stored secrets. Use /secrets set NAME to add one."]),
        (_state("message", name = "EXAMPLE_KEY", why = "vault_failed"), ["acct-a: EXAMPLE_KEY", "The vault request failed."]),
        (_state("read", name = "EXAMPLE_KEY"), ["acct-a: EXAMPLE_KEY", "secret_held"]),
    ]:
        if _texts(view(state)[0]) != want:
            fail(str(_texts(view(state)[0])) + ", not " + str(want))
    for why, want in [
        ("vault_enter_value", "EXAMPLE_KEY: Enter the value, then press Return to save."),
        ("vault_save_failed", "Could not save. Press Return to retry."),
        ("", "acct-a: EXAMPLE_KEY"),
    ]:
        if typed_line("acct-a", "EXAMPLE_KEY", why) != want:
            fail(typed_line("acct-a", "EXAMPLE_KEY", why))
    if view(_state("message", why = "vault_failed"), {"ui_text": {"vault_failed": "NO"}})[0]["children"][1]["text"] != "NO":
        fail("the layer's own words")

def test_the_names_are_rows():
    state = _state("names", names = ["A_KEY", "B_KEY"], lit = "B_KEY")
    rows = view(state)[0]["children"][0]
    if [(r["id"], r["selected"]) for r in rows["rows"]] != [("A_KEY", False), ("B_KEY", True)] or rows["headings"][0]["text"] != "acct-a: Secrets":
        fail(str(rows))
    def key(chord, repeat = False):
        return [a for a in event(state, {"kind": "key", "chord": chord, "repeat": repeat}) if a["do"] != "sound"]
    for chord, want in [
        ("ArrowDown", [{"do": "vault_point", "name": "A_KEY"}]),
        ("ArrowUp", [{"do": "vault_point", "name": "A_KEY"}]),
        ("Enter", [{"do": "vault_open", "action": "show", "name": "B_KEY"}]),
        ("Escape", [{"do": "card_dismiss"}]),
        ("Command+2", [{"do": "none"}]),
        ("A", [{"do": "none"}]),
    ]:
        if key(chord) != want:
            fail(chord + ": " + str(key(chord)))
    if key("Enter", True) != [{"do": "none"}]:
        fail("a held Return opens nothing")
    if event(state, {"kind": "row_picked", "list": "vault_names", "row": "A_KEY"})[-1] != {"do": "vault_open", "action": "show", "name": "A_KEY"}:
        fail("a press on a name opens it")
    if event(state, {"kind": "card_outside", "card": VAULT}) != [{"do": "card_dismiss"}]:
        fail("a press outside closes it")

def test_no_page_is_nothing():
    state = dict(_state("read"), modal = {"open": ""})
    if view(state) != [] or event(state, {"kind": "key", "chord": "Enter", "repeat": False}) != []:
        fail("with no page open nothing is the vault's")
