"""The dashboard's tab: the page the server lists for it, in the window (app/window_prax/elements/html_page.h).

A dashboard is a web page the person keeps beside their AIs; its address is the server's (a `dashboard` line of its
config). What nexus adds to a page is its profile's, by the dashboard's own id (window_config.star `dashboards`): a style sheet,
a script that runs before the page's own, and one panel to stretch to the first screen; a dashboard with no profile is
shown as it is. "@sprint" names the profile shipped here, for nova-sprint's page. v1.0.80: src/board.h, src/sprint.h
and src/view.cpp sprint.

One page serves every dashboard, and goes on running behind the other tabs, so that its tab is up to date when it is
chosen: its node is in the window's tree while the server lists a dashboard, shown or not.
"""

load("scripts/views/window_config.star", "client_config", "text_scale")

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

SPRINT = "@sprint"

# nova-sprint's page inside nexus: its logo and the link to its repository are not shown (matched by address, not
# place, and a footer that holds nothing else goes with it), its name is centred on its badge, and its working cells
# pulse by properties the page's engine animates.
SPRINT_STYLE = """.brand h1 { position: relative; } .brand h1 #logo { position: absolute; top: 50%; left: 0; width: 0 !important; height: 0 !important; visibility: hidden; }
.brand h1 #wordmark { display: inline !important; width: auto !important; position: relative; top: -.03em; }
a[href^="https://github.com/"][href$="/nova-sprint"], a[href^="https://github.com/"][href$="/nova-sprint/"] { display: none !important; }
footer:has(> a[href^="https://github.com/"][href$="/nova-sprint"]:only-child), footer:has(> a[href^="https://github.com/"][href$="/nova-sprint/"]:only-child) { display: none !important; }

@keyframes nexus-active { 0%,17%,100% {opacity:1} 58.5% {opacity:.55} }
@keyframes nexus-transfer { from {background-color:#a8d5ff} }
@media (prefers-reduced-motion: no-preference) {
  #overall .cell { animation-name:none; }
  #overall:not(.stopped) .cell.merging, #overall:not(.stopped) .cell.review,
  #overall:not(.stopped) .cell.fix, #overall:not(.stopped) .cell.working { animation-name:nexus-active; }
  .cell.flash { animation-name:nexus-transfer; }
}
"""

# Its panel that fills the first screen, while it is open: the panel's body takes the height to spare, so the pie's
# column and its divider reach the bottom while the pie stays at the top.
SPRINT_OPEN = ":not(.folded)"
SPRINT_BODY = " > .spend-body { flex: 1 1 auto; }\n"

# What its page says that nexus says otherwise: [what, the page's own word (None: whatever it says), nexus's]. The page
# names its section and column "friends"; those are its ids and its words, so they stand here only.
SPRINT_LABELS = [
    [":has(+ #friends-sub)", "Friends", "AIs"],
    ["#friends > :first-child > :first-child", "friend", "AI"],
    ["#wordmark", None, "nexus"],
]
SPRINT_VERSION = "#ver"   # where it says a version, nexus's own

# The page fills its chart once it has taken its first answer: until then a reload goes on showing the page as it was.
SPRINT_CHART = "#pie"
SPRINT_CHART_IF = "#landed"

def _look(profile, version):
    """The html_page fields of one entry of the layer's `dashboards`."""
    sprint = profile.get("style") == SPRINT
    fit = profile.get("fit_selector", "")
    look = {
        "style": SPRINT_STYLE if sprint else profile.get("style", ""),
        "prelude": profile.get("script") == SPRINT,
        "script": "" if profile.get("script") == SPRINT else profile.get("script", ""),
        "fit_selector": fit,
        "origin": profile.get("origin", ""),
    }
    if sprint:
        if fit:
            look["fit_open"] = fit + SPRINT_OPEN
            look["fit_style"] = fit + SPRINT_OPEN + SPRINT_BODY
        look["wait_child"] = SPRINT_CHART
        look["wait_if"] = SPRINT_CHART_IF
        labels = SPRINT_LABELS + ([[SPRINT_VERSION, None, version]] if version else [])
        look["labels"] = [{"selector": what, "from": said or "", "text": says} for what, said, says in labels]
    return look

def shows_page(state):
    """Whether the selected tab is a dashboard of the server's: its page fills the window under the header."""
    tabs = state.get("tabs", {})
    return any([t["id"] == tabs.get("selected") and bool(t.get("url")) for t in tabs.get("tabs", [])])

# The page there is, kept as it is and out of sight, in a tree that must name nothing (the lock's).
KEPT = {"kind": "html_page", "key": "dashboard", "shown": False}

def view(state, layer = {}):
    """The page's node: the selected dashboard's, else the first one's, made ready behind the tab that shows."""
    tabs = state.get("tabs", {})
    boards = [t for t in tabs.get("tabs", []) if t.get("url")]
    if not boards:
        return []
    config = client_config(layer)
    ui = config["ui_style"]
    asks = state.get("dashboard", {})
    shown = [t for t in boards if t["id"] == tabs.get("selected")]
    board = shown[0] if shown else boards[0]
    node = {
        "kind": "html_page",
        "key": "dashboard",
        "flex": "fill",
        "min_height": 0,
        "url": board["url"],
        "id": board.get("profile", ""),
        "shown": bool(shown),
        # Under a card, whose field may be a secret's, and with no server, it stays as it is and hears no key.
        "held": bool(state.get("modal", {}).get("open")) or bool(state.get("link", {}).get("holds")),
        "home": asks.get("home", 0),
        "reload": asks.get("reload", 0),
        "background_updates": config["ui_flags"].get("dashboard_background_updates", True),
        "retry_seconds": ui["dashboard_retry_seconds"],
        "zoom": text_scale(state, config),
        "scroll": {k: v for k, v in config["ui_scroll"].items() if k in _GLIDE},
        "failed": {
            "kind": "label",
            "key": "dashboard_failed",
            "text": config["ui_text"].get("dashboard_failed", ""),
            "role": "body",
            "tone": "axis_y",
            "align": "center",
            "wrap": "wrap",
            "margin_top": ui["body_size"],
        },
    }
    node.update(_look(config.get("dashboards", {}).get(board.get("profile", ""), {}), state.get("window", {}).get("version", "")))
    return [node]

# The ui_scroll values the page's own scrolling takes; the rest are a finger's.
_GLIDE = [
    "coast_decay_per_ms", "hold_pixels_per_second", "hold_tap_seconds", "spring_omega", "bump_pixels",
    "rubber_band_coefficient", "settle_pixels", "settle_speed", "coast_max_seconds", "spring_max_seconds",
]

def event(state, event, layer = {}):
    """A link that leaves the page opens in the system's browser, and the tab stays on the dashboard."""
    if event["kind"] == "link" and event.get("key") == "dashboard":
        return [{"do": "open_link", "url": event["url"]}]
    return []

_TEST_LAYER = {
    "dashboards": {"sprint": {"style": SPRINT, "script": SPRINT, "fit_selector": ".cost"},
                   "mine": {"style": "p { color: red }", "script": "var a = 1;", "origin": "https://board.test"}},
}

def _test_state(selected):
    return {"dashboard": {"home": 2, "reload": 1}, "window": {"version": "v9"}, "tabs": {"selected": selected, "tabs": [
        {"id": "5", "kind": "dashboard", "title": "Sprint", "url": "http://a.test/", "profile": "sprint"},
        {"id": "6", "kind": "dashboard", "title": "Mine", "url": "https://board.test/", "profile": "mine"},
        {"id": "7", "kind": "dashboard", "title": "Plain", "url": "https://c.test/", "profile": "Plain"},
        {"id": "8", "kind": "ai", "ai": "ada", "title": "ada"},
    ]}}

def test_each_dashboard_has_its_own_profile():
    sprint = view(_test_state("5"), _TEST_LAYER)[0]
    if sprint["url"] != "http://a.test/" or not sprint["shown"] or sprint["home"] != 2 or sprint["reload"] != 1:
        fail("the selected dashboard's page is shown")
    if not sprint["prelude"] or sprint["script"] or sprint["style"] != SPRINT_STYLE or not sprint["labels"]:
        fail("@sprint is the shipped profile")
    mine = view(_test_state("6"), _TEST_LAYER)[0]
    if mine["prelude"] or mine["script"] != "var a = 1;" or mine["origin"] != "https://board.test" or "labels" in mine:
        fail("a profile of the person's own is only what it says")
    plain = view(_test_state("7"), _TEST_LAYER)[0]
    if plain["prelude"] or plain["script"] or plain["style"] or plain["fit_selector"]:
        fail("a dashboard with no profile is a plain page")

def test_the_page_runs_behind_the_other_tabs():
    behind = view(_test_state("8"), _TEST_LAYER)[0]
    if behind["shown"] or behind["url"] != "http://a.test/" or shows_page(_test_state("8")):
        fail("behind an AI's tab the first dashboard is ready and not shown")
    if view({"tabs": {"tabs": [{"id": "1", "kind": "dashboard", "title": "Dashboard"}], "selected": "1"}}) != []:
        fail("a tab with no address has no page")

def test_a_link_opens_outside():
    if event({}, {"kind": "link", "key": "dashboard", "url": "https://x.test/"}) != [{"do": "open_link", "url": "https://x.test/"}]:
        fail("a link that leaves the page opens in the browser")
    if event({}, {"kind": "link", "key": "transcript", "url": "https://x.test/"}) != []:
        fail("another element's link is not this view's")
