"""What v1's window has that is older, odd or damaged: the import takes it or leaves it, and the counter finds what the import wrote.

usage: engine_import_accept_window_test.py <nexus-engine> <app_engine_import_accept> <engine_import_accept.py> <scratch directory>
A counter that is stricter than the import, or reads by another rule, stops the switch on a healthy v1.
"""
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile

ENGINE, ACCEPT, COUNT, SCRATCH = sys.argv[1:5]
LAYOUT = "tab-layout.json"
OLD = {LAYOUT: None}
COMPOSERS, KEPT = "nexus composers 1\n", "nexus kept drafts 2\n"


def typed(server, ai, held, draft):
    return f"composer {server} {ai} {len(held.encode())} {len(draft.encode())}\n{held}\n{draft}\n"


CASES = {
    "as it was left": {},
    "a layout with no selected": {LAYOUT: '{"version":1,"tabs":[["ai:birch","ais",""]]}', "tab-order.txt": "nexus tab order 1\nalder\n\nbirch"},
    "a layout of another version": {LAYOUT: '{"version":2,"selected":"ai:birch","tabs":[["ai:birch","ais",""]]}'},
    "a layout whose selected is no tab": {LAYOUT: '{"version":1,"selected":"ai:birch","tabs":[["ai:alder","ais",""]]}'},
    "a layout with a tab twice": {LAYOUT: '{"version":1,"selected":"","tabs":[["ai:birch","ais",""],["friend:birch","ais",""]]}'},
    "a layout with a row that is none": {LAYOUT: '{"version":1,"selected":"","tabs":[["ai:birch"]]}'},
    "a layout with the old names": {LAYOUT: '{"version":1,"selected":"friend:alder","tabs":[["friend:birch","friends",""],["friend:alder","friends",""]]}'},
    "a layout with the primary conversation": {LAYOUT: '{"version":1,"selected":"primary","tabs":[["primary","ais",""],["ai:birch","ais",""]]}'},
    "a layout with no tab": {LAYOUT: '{"version":1,"selected":"","tabs":[]}'},
    "a layout that is no JSON": {LAYOUT: "{"},
    "only the older files": OLD,
    "an order with no newline at its end": {**OLD, "tab-order.txt": "nexus tab order 1\nbirch\nalder"},
    "an order with odd lines": {**OLD, "tab-order.txt": "nexus tab order 1\nbirch\n\n-no name\nbirch\nalder\n"},
    "an order with another header": {**OLD, "tab-order.txt": "tab order\nbirch\n"},
    "the first selected-tab.txt": {**OLD, "selected-tab.txt": "nexus selected tab 1\nfriend birch"},
    "a selected-tab.txt with a line more": {**OLD, "selected-tab.txt": "nexus selected tab 2\nai birch\nmore\n"},
    "a terminal selected": {**OLD, "selected-tab.txt": "nexus selected tab 2\nterminal 1\n"},
    "no order and no selected tab": {**OLD, "tab-order.txt": None, "selected-tab.txt": None},
    "a text size with no newline": {"text-scale.txt": "nexus text scale 1\n-2"},
    "a text size that is none": {"text-scale.txt": "nexus text scale 1\nlarge\n"},
    "a text size with another header": {"text-scale.txt": "2\n"},
    "a layer that does not read": {"ui-layer.json": "{"},
    "a layer of another version": {"ui-layer.json": '{"version":2,"settings":{}}'},
    "changes that do not read": {"ui-layer-history.jsonl": "not JSON\n"},
    "no layer, and changes": {"ui-layer.json": None},
    "held and typed the same": {"composers.txt": COMPOSERS + typed("localhost", "alder", "yes", "yes"), "kept-drafts.txt": None},
    "a kept draft that has the saved one in it": {"composers.txt": COMPOSERS + typed("localhost", "alder", "", "One"),
                                                  "kept-drafts.txt": KEPT + "draft localhost alder 8\nOne more\n"},
    "nothing typed to the AI whose goal was held": {"composers.txt": COMPOSERS + typed("localhost", "alder", "", "One"), "kept-drafts.txt": None},
    "a draft where a goal was held": {"composers.txt": COMPOSERS + typed("localhost", "birch", "", "Wait for the logs"), "kept-drafts.txt": None},
    "a goal typed where a goal was held": {"composers.txt": COMPOSERS + typed("localhost", "birch", "", "/goal Paint it"), "kept-drafts.txt": None},
    "a picture typed where a goal was held": {"composers.txt": COMPOSERS + typed("localhost", "birch", "", "Look\n/made/up/gate.png"), "kept-drafts.txt": None},
    "a composers.txt that is cut": {"composers.txt": (COMPOSERS + typed("localhost", "alder", "", "One"))[:-3]},
    "a composers.txt with an AI twice": {"composers.txt": COMPOSERS + typed("localhost", "alder", "", "One") + typed("localhost", "alder", "", "Two")},
    "a kept-drafts.txt with another header": {"kept-drafts.txt": "nexus kept drafts 1\n"},
    "a config that does not read": {"config": "server\n"},
    "a config with a word v1 does not know": {"config": "server elsewhere\nserver-at elsewhere\n"},
    "a config that names none, and one other server typed to": {
        "config": None, "composers.txt": COMPOSERS + typed("elsewhere", "alder", "held", "One"), "kept-drafts.txt": None,
        "session-quiet.txt": '"elsewhere 1 alder acct-north" 1\n'},
    "a window linked to another machine": {"config": "server garden\n", "composers.txt": COMPOSERS + typed("garden", "alder", "", "There") +
                                           typed("localhost", "birch", "", "Here"), "kept-drafts.txt": KEPT + "draft garden birch 5\nThere\n"},
    "a window that names this machine": {"config": f"server {socket.gethostname()}\n",
                                         "composers.txt": COMPOSERS + typed(socket.gethostname(), "alder", "", "Mine")},
    "a quiet row that is none": {"session-quiet.txt": '"localhost 1 alder acct-north" 1\n"cut\n"localhost 2 birch acct-north" 1\n'},
    "no window at all": {name: None for name in ("ui-layer.json", "ui-layer-history.jsonl", LAYOUT, "tab-order.txt", "selected-tab.txt",
                                                 "text-scale.txt", "config", "session-quiet.txt", "composers.txt", "kept-drafts.txt")},
}


def said(*words):
    r = subprocess.run([str(word) for word in words], capture_output=True, text=True)
    assert r.returncode == 0, f"{Path(words[0]).name} exited {r.returncode}: {r.stdout[-600:]}{r.stderr[-1500:]}"
    return r.stdout


wrong = []
with tempfile.TemporaryDirectory(dir=SCRATCH) as at:
    root = Path(at).resolve()
    said(ACCEPT, "fixture", root / "v1")
    seen = set()
    for n, (what, files) in enumerate(CASES.items()):
        client, to = root / f"client-{n}", root / f"v2-{n}"
        shutil.copytree(root / "v1-client", client)
        for name, text in files.items():
            (client / name).unlink(missing_ok=True)
            if text is not None:
                (client / name).write_text(text)
        try:
            said(ENGINE, "import", "--from", root / "v1", "--to", to, "--home", root / "v1-home", "--client", client)
            v2 = said(ACCEPT, "counts", to, "--quick").splitlines()
            v1 = said(sys.executable, "-I", COUNT, root / "v1", root / "v1-home", client, "--quick").splitlines()
            differ = [(a, b) for a, b in zip(v1, v2) if a != b] or (len(v1) != len(v2) and [("lines", len(v1), len(v2))])
            assert not differ, f"v1 and v2 differ: {differ}"
            seen.add(tuple(line for line in v2 if line.startswith("window_")))
            print("ok  ", what)
        except AssertionError as e:
            wrong.append(what)
            print("FAIL", what, e)
        shutil.rmtree(to, ignore_errors=True)
    # A file the import could not take stays in v1, and it says which: without that one all the rest is compared as ever.
    client, to = root / "client-shut", root / "v2-shut"
    shutil.copytree(root / "v1-client", client)
    (client / "composers.txt").rename(root / "typed")
    (client / "composers.txt").symlink_to(root / "typed")
    out = said(ENGINE, "import", "--from", root / "v1", "--to", to, "--home", root / "v1-home", "--client", client)
    assert "came over with something missing: v1's composers.txt is not carried: " in out, out
    counted = lambda *how: said(sys.executable, "-I", COUNT, root / "v1", root / "v1-home", client, "--quick", *how)
    without = ("--without", "client:composers.txt")
    v2 = said(ACCEPT, "counts", to, "--quick")
    assert counted() != v2 and counted(*without) == v2, "the notice frees the file it names, whole, and no more"
    (to / "session-quiet.txt").unlink()
    assert counted(*without) != said(ACCEPT, "counts", to, "--quick"), "a quiet conversation that is lost is hidden by a notice about the drafts"
assert not wrong, wrong
assert len(seen) > 12, "the cases hardly differ: the lines compared say too little"
print("engine_import_accept_window_test: passed")
