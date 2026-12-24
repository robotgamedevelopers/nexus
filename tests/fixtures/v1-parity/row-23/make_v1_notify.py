"""Writes kinds.txt and notify.tsv: the notify kinds and nexus_bus_status notify's answers at release v1.0.80
(6f6b54693). The kinds are read from v1.0.80's own source, never typed here; the two answer texts and the parsing are
transcribed from src/sync/hub.cpp:1040-1077 of that tag (Hub::busStatus). Run in this directory:

    git show v1.0.80:src/sync/friend_notes.cpp > <somewhere>/friend_notes.cpp
    python3 -I make_v1_notify.py <somewhere>/friend_notes.cpp
"""
import re
import sys

source = open(sys.argv[1], encoding="utf-8").read()
KINDS = re.findall(r'"([^"]+)"', re.search(r"kNames\[\] = \{(.*?)\};", source, re.S).group(1))

# id, kinds off before, the action line after "notify".
CASES = [
    ("N01", "", ""),
    ("N02", "", " off human"),
    ("N03", "", " on human"),
    ("N04", "", " off pips"),
    ("N05", "", " off stopped"),
    ("N06", "", " off goal,model,blocked"),
    ("N07", "goal,model,blocked", " on model,blocked"),
    ("N08", "", " off  turn-ended , session-broke"),
]


def answer(off, action):
    if action:
        on = action.startswith(" on ")
        named = [kind.strip(" ") for kind in action[4 if on else 5:].split(",")]
        for kind in named:
            if kind not in KINDS:
                return 'No kind named "' + kind + '". The kinds: ' + ", ".join(KINDS) + "."
        off = off - set(named) if on else off | set(named)
    shown = [", ".join(k for k in KINDS if (k in off) == want) or "none" for want in (False, True)]
    return "Friend notes you get: " + shown[0] + ".\\nOff: " + shown[1] + "."


with open("kinds.txt", "w", encoding="utf-8", newline="\n") as out:
    out.write("".join(kind + "\n" for kind in KINDS))
with open("notify.tsv", "w", encoding="utf-8", newline="\n") as out:
    out.write("# id\tkinds off before (- none)\taction\texpected nexus_bus_status reply (\\n escaped)\n")
    for case, before, action in CASES:
        off = set(before.split(",")) if before else set()
        out.write("\t".join((case, before or "-", "notify" + action, answer(off, action))) + "\n")
