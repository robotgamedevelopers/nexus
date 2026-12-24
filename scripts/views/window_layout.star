"""Where the window's tabs stand: the groups of tab_groups, in order, and in each the tabs the person moved into it
(v1.0.80: src/model.h Model, its groups).

A tab's group is its kind's, until the person moves it into one whose accepts_from names the group it is in. The engine
keeps what they left (app/engine/tab_layout.h, state "tabs" "layout": [[id, group], ...], "" for a tab in its kind's own
group); this module says what it means, so an edited tab_groups holds at once: a tab never moved out goes where its kind now
goes, and a place no longer allowed is given up for the kind's own.
"""

# No __exports__: these are the window's own calls (StarlarkHost::call), not functions an AI may call by RPC.

def accepts(groups, source, target):
    """Whether a tab of group `source` may be moved into `target`."""
    return source == target or any([g["id"] == target and source in g.get("accepts_from", []) for g in groups])

def _reachable(groups, home, target):
    """Whether moves that are allowed lead from `home` to `target`: a tab may have come there in several."""
    seen = [home]
    for _ in groups:
        seen = seen + [g["id"] for g in groups if g["id"] not in seen and any([accepts(groups, s, g["id"]) for s in seen])]
    return target in seen

def placed(tabs, layout, groups):
    """The tabs in the order the window shows them, each with its "group" and its kind's own, "home". Those the layout does not name stand after the
    others of their group, in the window's own order."""
    wanted = {row[0]: row[1] for row in layout}
    order = {row[0]: i for i, row in enumerate(layout)}
    grouped = {g["id"]: [] for g in groups}
    for i, tab in enumerate(tabs):
        kind = tab.get("kind", "ai")
        home = [g["id"] for g in groups if kind in g["types"]]
        if not home:
            continue
        want = wanted.get(tab["id"]) or home[0]
        group = want if want == home[0] or _reachable(groups, home[0], want) else home[0]
        grouped[group].append((order.get(tab["id"], len(layout) + i), dict(tab, group = group, home = home[0])))
    out = []
    for g in groups:
        out.extend([tab for _, tab in sorted(grouped[g["id"]], key = lambda row: row[0])])
    return out

def move(shown, layout, id, group, to, select = False):
    """The actions that put tab `id` at place `to` of `group`, counted without it; `shown` is placed()'s list. Within a
    group of one kind, with nothing yet moved out of its own, the window's own order holds the move."""
    tab = [t for t in shown if t["id"] == id][0]
    members = [t for t in shown if t["group"] == group]
    if not layout and tab["group"] == group and all([t.get("kind") == tab.get("kind") for t in members]):
        action = {"do": "move_tab", "id": id, "to": to, "strip": [t["id"] for t in members]}
        return [dict(action, select = True) if select else action]
    rest = [t for t in shown if t["id"] != id]
    others = [t["id"] for t in rest if t["group"] == group]
    ids = [t["id"] for t in rest]
    at = ids.index(others[to]) if to < len(others) else ids.index(others[-1]) + 1 if others else len(ids)
    rows = [[t["id"], t["group"] if t["group"] != t["home"] else ""] for t in rest]
    rows.insert(at, [id, group if group != tab["home"] else ""])
    return [{"do": "arrange_tabs", "tabs": rows}] + ([{"do": "select_tab", "id": id}] if select else [])

_TEST_GROUPS = [
    {"id": "a", "types": ["dashboard"], "accepts_from": ["b"]},
    {"id": "b", "types": ["ai"], "accepts_from": ["c"]},
    {"id": "c", "types": ["terminal"]},
]
_TEST_TABS = [{"id": "1", "kind": "dashboard"}, {"id": "2", "kind": "ai"}, {"id": "3", "kind": "ai"}, {"id": "4", "kind": "terminal"}]

def _test_ids(layout, groups = _TEST_GROUPS):
    return [t["group"] + t["id"] for t in placed(_TEST_TABS, layout, groups)]

def test_placed():
    for layout, want in [
        ([], ["a1", "b2", "b3", "c4"]),
        ([["3", "b"], ["2", "b"]], ["a1", "b3", "b2", "c4"]),
        ([["3", "a"], ["1", "a"]], ["a3", "a1", "b2", "c4"]),
        ([["3", "b"]], ["a1", "b3", "b2", "c4"]),          # one that came since stands last
        ([["4", "a"]], ["a4", "a1", "b2", "b3"]),          # through b, each step allowed
        ([["1", "c"], ["2", "gone"]], ["a1", "b2", "b3", "c4"]),   # not allowed, and no such group: its own
    ]:
        if _test_ids(layout) != want:
            fail(str(layout) + ": " + str(_test_ids(layout)))
    closed = [dict(g, accepts_from = []) for g in _TEST_GROUPS]
    if _test_ids([["3", "a"], ["1", "a"]], closed) != ["a1", "b3", "b2", "c4"]:
        fail("groups that stop accepting give their tabs back")

def test_only_a_moved_tab_keeps_its_group():
    groups = [{"id": "a", "types": ["dashboard"], "accepts_from": ["b"]}, {"id": "b", "types": ["ai", "terminal"], "accepts_from": ["a"]}]
    layout = move(placed(_TEST_TABS, [], groups), [], "3", "a", 0)[0]["tabs"]
    if _test_ids(layout, groups) != ["a3", "a1", "b2", "b4"]:
        fail("moved: " + str(_test_ids(layout, groups)))
    edited = [dict(groups[0], types = []), dict(groups[1], types = ["ai", "terminal", "dashboard"])]
    if _test_ids(layout, edited) != ["a3", "b1", "b2", "b4"]:
        fail("a kind given to another group takes its tabs there, but for one the person moved: " + str(_test_ids(layout, edited)))

def test_move():
    shown = placed(_TEST_TABS, [], _TEST_GROUPS)
    if move(shown, [], "2", "b", 1) != [{"do": "move_tab", "id": "2", "to": 1, "strip": ["2", "3"]}]:
        fail("a move within its own group is the strip's")
    if move(shown, [], "3", "a", 0) != [{"do": "arrange_tabs", "tabs": [["3", "a"], ["1", ""], ["2", ""], ["4", ""]]}]:
        fail("a move into another group is an arrangement")
    if move(shown, [], "3", "a", 1, True)[0]["tabs"] != [["1", ""], ["3", "a"], ["2", ""], ["4", ""]]:
        fail("past its last tab too")
    layout = [["3", "a"], ["1", "a"]]
    shown = placed(_TEST_TABS, layout, _TEST_GROUPS)
    if move(shown, layout, "3", "a", 1, True) != [
        {"do": "arrange_tabs", "tabs": [["1", ""], ["3", "a"], ["2", ""], ["4", ""]]}, {"do": "select_tab", "id": "3"}]:
        fail("and among tabs of another kind")
