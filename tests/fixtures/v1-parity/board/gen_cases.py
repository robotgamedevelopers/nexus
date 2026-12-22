#!/usr/bin/env python3
"""Writes cases.json: v1's board behaviour (release v1.0.80, 6f6b54693) as data, for the v2 parity test.

Every expected text here is transcribed from v1's source, not from a running server; README.md cites the line each
string comes from. Run `python3 -I gen_cases.py > cases.json` from this directory; the output is committed, and this
script is kept so the 20-line listings are not typed by hand.

Placeholders (README.md, "Placeholders"):
  {X}        an id bound earlier in the scenario (by a step's "bind")
  {T}        any UTC time as v1 prints it, YYYY-MM-DDTHH:MM:SSZ (src/sync/notes.cpp utcTime)
  {work:ai}  that AI's work directory, absolute, as the server knows it
  {winner}   in a race step, the taker that won
"""
import json
import sys

T = "{T}"
RIGHT_LINE = "Posted by you for others"


# src/sync/notes.cpp boardText, lines 558-563: one note's line.
def line(nid, frm, viewer, to="", files=0, taken=None, first=""):
    s = nid + "  " + T + "  from " + frm
    if to != "" and to != viewer:
        s += " to " + to
    if files:
        s += "  [" + str(files) + " file" + ("" if files == 1 else "s") + "]"
    if taken:
        s += "  taken by " + taken + " at " + T
    return s + "  " + first


# src/sync/notes.cpp boardText, lines 569-577: the sections, in order, then the count of those not shown.
def board(shared=(), for_you=(), private=(), posted=(), more=0):
    def section(title, lines):
        return title + ("\n(none)" if not lines else "".join("\n" + l for l in lines))
    out = section("Shared", shared) + "\n\n" + section("For you", for_you) + "\n\n" + section("Private", private)
    if posted:
        out += "\n\n" + section(RIGHT_LINE, posted)
    if more:
        out += ("\n\n" + str(more) + " more open note" + ("" if more == 1 else "s") +
                " not shown; board all lists every note, the taken ones too.")
    return out


# src/server/drivers.cpp notesQuery, lines 3675-3678: a post's receipt.
def posted(bind, where, files=0):
    return "Posted {" + bind + "} " + where + ("" if not files else ", with " + str(files) + " file(s)") + "."


SHARED = "on the shared board"
PRIVATE = "on your private board"


def to_part(ai):
    return "on " + ai + "'s part of the board"


# src/sync/notes.cpp noteFor, lines 522 and 527.
def taken_by(nid, who):
    return "{" + nid + "} was already taken by " + who + " at " + T + "."


def no_note(nid_text):
    return "No note " + nid_text + " on your board (nexus_bus_status board lists it)."


# src/server/note_store.cpp copyOut, lines 396-397.
def already_there(f, nid):
    return (f + " is already in your work directory; nothing was copied. Move it aside, or save the others one by one "
            "with board save {" + nid + "} <name>.")


# src/server/drivers.cpp, lines 3800-3804 and 3776: save's and take's answers.
def saved(n, ai):
    return "Saved (" + str(n) + " file(s) copied into {work:" + ai + "})."


def took(nid, n=0, ai=None):
    files = "" if n == 0 else " (" + str(n) + " file(s) copied into {work:" + ai + "})"
    return "Took {" + nid + "} off the board" + files + "."


# src/server/note_store.cpp check, lines 280-281.
def outside(given):
    return (given + " is outside your work directory and your own temporary directory; attach only files from those "
            "(nexus's file rule).")


def ok(as_, args, text, bind=None):
    s = {"as": as_, "args": args, "isError": False, "text": text}
    if bind:
        s["bind"] = bind
    return s


def err(as_, args, text):
    return {"as": as_, "args": args, "isError": True, "text": text}


def post(text, to=None, attach=None):
    a = {"action": "board post", "text": text}
    if to is not None:
        a["to"] = to
    if attach is not None:
        a["attach"] = attach
    return a


def act(action, id_=None, name=None):
    a = {"action": action}
    if id_ is not None:
        a["id"] = id_
    if name is not None:
        a["name"] = name
    return a


def file_(ai, path, content):
    return {"setup": "file", "ai": ai, "path": path, "content": content}


def expect_file(ai, path, content):
    return {"expect": "file", "ai": ai, "path": path, "content": content}


def expect_no_file(ai, path):
    return {"expect": "no-file", "ai": ai, "path": path}


scenarios = []

# 1. An empty board: three sections, each "(none)"; no "Posted by you" section and no count.
scenarios.append({"name": "empty-board", "cite": ["src/sync/notes.cpp:569-573"], "steps": [
    ok("cy", act("board"), board()),
    ok("cy", act("board all"), board()),
]})

# 2. Who sees what, the sections, read, take, board all (tests/server/notes_test.cpp board(), theBoard()).
first_s = "Who takes the build?"
scenarios.append({"name": "sections-read-take", "cite": [
    "src/sync/notes.cpp:485,546-589", "src/sync/notes.cpp:518-540", "src/server/drivers.cpp:3667-3678,3732-3809",
    "tests/server/notes_test.cpp:191-228"], "steps": [
    file_("ada", "log.txt", "0123456789"),
    ok("ada", post("Who takes the build?\nIt is red."), posted("S", SHARED), bind="S"),
    ok("ada", post("For you", to="bo", attach=["log.txt"]), posted("D", to_part("bo"), 1), bind="D"),
    ok("ada", post("Remember the profile", to="ada"), posted("P", PRIVATE), bind="P"),
    ok("ada", act("board"), board(
        shared=[line("{S}", "ada", "ada", first=first_s)],
        private=[line("{P}", "ada", "ada", to="ada", first="Remember the profile")],
        posted=[line("{D}", "ada", "ada", to="bo", files=1, first="For you")])),
    ok("bo", act("board"), board(
        shared=[line("{S}", "ada", "bo", first=first_s)],
        for_you=[line("{D}", "ada", "bo", to="bo", files=1, first="For you")])),
    ok("cy", act("board"), board(shared=[line("{S}", "ada", "cy", first=first_s)])),
    # board read (src/sync/notes.cpp readText, 580-589).
    ok("cy", act("board read", "{S}"), "{S} from ada on the shared board, posted {T}\n\nWho takes the build?\nIt is red."),
    ok("bo", act("board read", "{D}"), "{D} from ada to bo, posted {T}\n\nFor you\n\nFiles (board save {D} [<name>] "
       "copies them into your work directory):\n  log.txt  10 bytes"),
    ok("ada", act("board read", "{P}"), "{P} from ada (private), posted {T}\n\nRemember the profile"),
    err("cy", act("board read", "{D}"), no_note("{D}")),
    err("cy", act("board read", "{P}"), no_note("{P}")),
    err("bo", act("board read", "{P}"), no_note("{P}")),
    err("cy", act("board read", "nb-99999"), no_note("nb-99999")),
    err("cy", act("board take", "{D}"), no_note("{D}")),
    err("cy", act("board take", "{P}"), no_note("{P}")),
    err("cy", act("board save", "{D}"), no_note("{D}")),
    # A take with no files; the next taker is told who and when, and read and save say the same.
    ok("bo", act("board take", "{S}"), took("S")),
    err("cy", act("board take", "{S}"), taken_by("S", "bo")),
    err("cy", act("board read", "{S}"), taken_by("S", "bo")),
    err("cy", act("board save", "{S}"), taken_by("S", "bo")),
    err("bo", act("board take", "{S}"), taken_by("S", "bo")),
    # The poster may take a note to bo; here ada's work dir already holds log.txt, so the take is refused whole and
    # the note stays (src/server/drivers.cpp 3789-3806, note_store.cpp copyOut 393-399).
    err("ada", act("board take", "{D}"), already_there("log.txt", "D")),
    expect_file("ada", "log.txt", "0123456789"),
    ok("bo", act("board take", "{D}"), took("D", 1, "bo")),
    expect_file("bo", "log.txt", "0123456789"),
    err("ada", act("board take", "{D}"), taken_by("D", "bo")),
    ok("cy", act("board"), board()),
    ok("cy", act("board all"), board(shared=[line("{S}", "ada", "cy", taken="bo", first=first_s)])),
    ok("ada", act("board all"), board(
        shared=[line("{S}", "ada", "ada", taken="bo", first=first_s)],
        private=[line("{P}", "ada", "ada", to="ada", first="Remember the profile")],
        posted=[line("{D}", "ada", "ada", to="bo", files=1, taken="bo", first="For you")])),
    ok("bo", act("board all"), board(
        shared=[line("{S}", "ada", "bo", taken="bo", first=first_s)],
        for_you=[line("{D}", "ada", "bo", to="bo", files=1, taken="bo", first="For you")])),
    ok("ada", act("board"), board(private=[line("{P}", "ada", "ada", to="ada", first="Remember the profile")])),
]})

# 3. A note to one AI may be taken by its poster or that AI; `to` with the nexus/ prefix is the AI.
scenarios.append({"name": "directed-take-and-prefix", "cite": [
    "src/sync/notes.cpp:485,531-540", "src/server/drivers.cpp:3409-3411,3672-3678"], "steps": [
    ok("ada", post("ping", to="bo"), posted("X", to_part("bo")), bind="X"),
    ok("ada", act("board take", "{X}"), took("X")),
    err("bo", act("board take", "{X}"), taken_by("X", "ada")),
    ok("ada", post("hi there", to="nexus/bo"), posted("N", to_part("bo")), bind="N"),
    ok("bo", act("board"), board(for_you=[line("{N}", "ada", "bo", to="bo", first="hi there")])),
    ok("bo", act("board take", "{N}"), took("N")),
    ok("cy", post("mine alone", to="cy"), posted("C", PRIVATE), bind="C"),
    err("ada", act("board take", "{C}"), no_note("{C}")),
    ok("cy", act("board take", "{C}"), took("C")),
    ok("cy", act("board all"), board(private=[line("{C}", "cy", "cy", to="cy", taken="cy", first="mine alone")])),
]})

# 4. The listing: the newest 20 open, newest first, first line only, then how many more are open (boardListing()).
listing = [ok("ada", post("note " + str(i) + "\nsecond line"), posted("L" + str(i), SHARED), bind="L" + str(i))
           for i in range(1, 26)]
listing.append(ok("bo", act("board take", "{L25}"), took("L25")))
listing.append(ok("cy", act("board"), board(
    shared=[line("{L" + str(i) + "}", "ada", "cy", first="note " + str(i)) for i in range(24, 4, -1)], more=4)))
listing.append(ok("cy", act("board all"), board(
    shared=[line("{L25}", "ada", "cy", taken="bo", first="note 25")] +
           [line("{L" + str(i) + "}", "ada", "cy", first="note " + str(i)) for i in range(24, 0, -1)])))
scenarios.append({"name": "listing-newest-20", "cite": ["src/sync/notes.cpp:546-577", "src/sync/notes.h:34",
                                                         "tests/server/notes_test.cpp:230-246"], "steps": listing})

# 5. The cut is across sections: cy's private note is the 21st newest, so Private reads (none) and one more is open.
one_more = [ok("cy", post("my own, oldest", to="cy"), posted("O", PRIVATE), bind="O")]
one_more += [ok("ada", post("shared " + str(i)), posted("M" + str(i), SHARED), bind="M" + str(i)) for i in range(1, 21)]
one_more.append(ok("cy", act("board"), board(
    shared=[line("{M" + str(i) + "}", "ada", "cy", first="shared " + str(i)) for i in range(20, 0, -1)], more=1)))
one_more.append(ok("ada", act("board"), board(
    shared=[line("{M" + str(i) + "}", "ada", "ada", first="shared " + str(i)) for i in range(20, 0, -1)])))
one_more.append(ok("bo", act("board take", "{M20}"), took("M20")))
one_more.append(ok("cy", act("board"), board(
    shared=[line("{M" + str(i) + "}", "ada", "cy", first="shared " + str(i)) for i in range(19, 0, -1)],
    private=[line("{O}", "cy", "cy", to="cy", first="my own, oldest")])))
scenarios.append({"name": "listing-cut-across-sections", "cite": ["src/sync/notes.cpp:549-577"], "steps": one_more})

# 6. A first line over 100 characters is cut to 97 and "..." (src/sync/notes.cpp firstLine, 48-57).
long_first = "a" * 120
scenarios.append({"name": "first-line-cut", "cite": ["src/sync/notes.cpp:48-57"], "steps": [
    ok("ada", post(long_first + "\nrest"), posted("F", SHARED), bind="F"),
    ok("bo", act("board"), board(shared=[line("{F}", "ada", "bo", first="a" * 97 + "...")])),
    ok("bo", act("board read", "{F}"), "{F} from ada on the shared board, posted {T}\n\n" + long_first + "\nrest"),
]})

# 7. A post's refusals by its text and recipient (src/sync/notes.cpp postNote, 487-516).
scenarios.append({"name": "post-refusals", "cite": ["src/sync/notes.cpp:487-516", "src/sync/notes.h:33-35"], "steps": [
    err("ada", post("x", to="zed"),
        "Post to an AI of this nexus, to yourself, or (no `to`) to the shared board; zed is not one."),
    err("ada", post(" \n\t"), "A note needs text."),
    err("ada", post("x" * 4001), "A note is at most 4000 characters."),
    ok("ada", post("x" * 4000), posted("A", SHARED), bind="A"),
    ok("ada", post("é" * 4000), posted("E", SHARED), bind="E"),
    err("ada", post("é" * 4001), "A note is at most 4000 characters."),
    ok("bo", act("board"), board(shared=[line("{E}", "ada", "bo", first="é" * 97 + "..."),
                                         line("{A}", "ada", "bo", first="x" * 97 + "...")])),
]})

# 8. 50 open notes per author; a taken one is not open (postNote 508-512; notes_test.cpp 222-227).
cap = [ok("ada", post("n" + str(i)), posted("K" + str(i), SHARED), bind="K" + str(i)) for i in range(1, 51)]
cap.append(err("ada", post("one more"),
               "You have 50 notes on the board, the most one AI may have; take one off (board take <id>) first."))
cap.append(err("ada", post("one more", to="ada"),
               "You have 50 notes on the board, the most one AI may have; take one off (board take <id>) first."))
cap.append(ok("bo", post("bo is not capped by ada"), posted("B", SHARED), bind="B"))
cap.append(ok("bo", act("board take", "{K1}"), took("K1")))
cap.append(ok("ada", post("one more"), posted("K51", SHARED), bind="K51"))
scenarios.append({"name": "open-cap-50", "cite": ["src/sync/notes.cpp:508-512", "src/sync/notes.h:35"], "steps": cap})

# 9. Attach: where files may come from and what they may be (src/server/note_store.cpp check, 270-333; the caps in
# src/sync/notes.cpp postNote, 500-507). Nothing refused is posted.
MB = 1024 * 1024
attach = [
    file_("ada", "real.txt", "real"),
    {"setup": "symlink", "ai": "ada", "path": "link.txt", "target": "real.txt"},
    {"setup": "hardlink", "ai": "ada", "path": "hard.txt", "target": "real.txt"},
    {"setup": "dir", "ai": "ada", "path": "adir"},
    file_("ada", "a/same.txt", "one"),
    file_("ada", "b/same.txt", "two"),
    {"setup": "sparse", "ai": "ada", "path": "big.bin", "size": 10 * MB + 1},
    {"setup": "sparse", "ai": "ada", "path": "max.bin", "size": 10 * MB},
    file_("bo", "secret.txt", "bo's"),
]
for i in range(1, 7):
    attach.append({"setup": "sparse", "ai": "ada", "path": "nine" + str(i) + ".bin", "size": 9 * MB})
attach += [
    err("ada", post("t", attach=["/nexus-v1-parity-outside/x.txt"]), outside("/nexus-v1-parity-outside/x.txt")),
    err("ada", post("t", attach=["../bo/secret.txt"]), outside("../bo/secret.txt")),
    err("ada", post("t", attach=["{work:bo}/secret.txt"]), outside("{work:bo}/secret.txt")),
    err("ada", post("t", attach=["./real.txt"]), outside("./real.txt")),
    err("ada", post("t", attach=["missing.txt"]), "missing.txt: no such file."),
    err("ada", post("t", attach=["link.txt"]), "link.txt goes through a symbolic link; attach the file by its own path."),
    err("ada", post("t", attach=["hard.txt"]),
        "hard.txt has other hard links, which may be outside your work directory; attach a copy."),
    err("ada", post("t", attach=["adir"]), "adir is not a regular file."),
    err("ada", post("t", attach=["a/same.txt", "b/same.txt"]),
        "Two files are named same.txt; a note's files have one name each."),
    err("ada", post("t", attach=["big.bin"]), "big.bin is over 10 MB, the most one attached file may be."),
    err("ada", post("t", attach=["nine" + str(i) + ".bin" for i in range(1, 7)]),
        "The files come to over 50 MB, the most one note may carry."),
    ok("bo", act("board"), board()),
    ok("ada", post("ten exactly", attach=["max.bin"]), posted("Z", SHARED, 1), bind="Z"),
    ok("ada", post("by its whole path", attach=["{work:ada}/a/same.txt"]), posted("W", SHARED, 1), bind="W"),
    ok("bo", act("board read", "{W}"), "{W} from ada on the shared board, posted {T}\n\nby its whole path\n\nFiles "
       "(board save {W} [<name>] copies them into your work directory):\n  same.txt  3 bytes"),
    ok("bo", act("board read", "{Z}"), "{Z} from ada on the shared board, posted {T}\n\nten exactly\n\nFiles "
       "(board save {Z} [<name>] copies them into your work directory):\n  max.bin  10485760 bytes"),
]
scenarios.append({"name": "attach-scope-and-limits", "cite": ["src/server/note_store.cpp:192-207,270-333",
                                                              "src/sync/notes.cpp:500-507",
                                                              "src/server/drivers.cpp:3679-3731"], "steps": attach})

# 10. Save: copies into the reader's work dir, never over a file there (the whole copy refused), one by name, and the
# note stays on the board; take refuses the same way and then the note goes with its files.
scenarios.append({"name": "save-never-overwrites", "cite": ["src/server/note_store.cpp:365-424",
                                                            "src/server/drivers.cpp:3732-3809"], "steps": [
    file_("ada", "build.log", "red at step 4"),
    file_("ada", "notes.md", "two"),
    ok("ada", post("logs", attach=["build.log", "notes.md"]), posted("L", SHARED, 2), bind="L"),
    ok("bo", act("board read", "{L}"), "{L} from ada on the shared board, posted {T}\n\nlogs\n\nFiles (board save {L} "
       "[<name>] copies them into your work directory):\n  build.log  13 bytes\n  notes.md  3 bytes"),
    ok("bo", act("board save", "{L}", name="notes.md"), saved(1, "bo")),
    expect_file("bo", "notes.md", "two"),
    expect_no_file("bo", "build.log"),
    err("bo", act("board save", "{L}"), already_there("notes.md", "L")),
    expect_no_file("bo", "build.log"),
    ok("bo", act("board save", "{L}", name="build.log"), saved(1, "bo")),
    expect_file("bo", "build.log", "red at step 4"),
    err("bo", act("board save", "{L}", name="nope.txt"), "{L} carries no file named nope.txt."),
    file_("cy", "build.log", "cy's own"),
    err("cy", act("board save", "{L}"), already_there("build.log", "L")),
    expect_file("cy", "build.log", "cy's own"),
    expect_no_file("cy", "notes.md"),
    ok("cy", act("board save", "{L}", name="notes.md"), saved(1, "cy")),
    expect_file("cy", "build.log", "cy's own"),
    ok("dee", act("board save", "{L}"), saved(2, "dee")),
    ok("bo", act("board"), board(shared=[line("{L}", "ada", "bo", files=2, first="logs")])),
    ok("ada", post("plain"), posted("Q", SHARED), bind="Q"),
    err("bo", act("board save", "{Q}"), "{Q} carries no files."),
    err("bo", act("board take", "{L}"), already_there("build.log", "L")),
    ok("bo", act("board"), board(shared=[line("{Q}", "ada", "bo", first="plain"),
                                         line("{L}", "ada", "bo", files=2, first="logs")])),
    {"setup": "remove", "ai": "dee", "path": "build.log"},
    {"setup": "remove", "ai": "dee", "path": "notes.md"},
    ok("dee", act("board take", "{L}"), took("L", 2, "dee")),
    expect_file("dee", "build.log", "red at step 4"),
    err("bo", act("board save", "{L}"), taken_by("L", "dee")),
    err("bo", act("board read", "{L}"), taken_by("L", "dee")),
]})

# 11. The race: of any number of takers at once exactly one wins, with the files; each other is told who and when,
# and no loser keeps a copy (src/server/drivers.cpp 3738-3809; models/Notes.tla OneTaker; docs/notes.md "A take is
# atomic").
scenarios.append({"name": "race-take-with-file", "cite": ["src/server/drivers.cpp:3738-3809", "src/sync/notes.cpp:531-540",
                                                          "docs/notes.md (The board)"], "repeat": 8, "steps": [
    file_("ada", "claim.txt", "the task"),
    ok("ada", post("claim me", attach=["claim.txt"]), posted("R", SHARED, 1), bind="R"),
    {"race": {"takers": ["bo", "cy", "dee"], "args": act("board take", "{R}")},
     "winnerText": took("R", 1, "{winner}"), "loserText": taken_by("R", "{winner}"),
     "winnerFile": {"path": "claim.txt", "content": "the task"}},
    ok("ada", act("board all"), board(shared=[line("{R}", "ada", "ada", files=1, taken="{winner}", first="claim me")])),
]})
scenarios.append({"name": "race-take-no-file", "cite": ["src/sync/notes.cpp:531-540"], "repeat": 16, "steps": [
    ok("ada", post("first to take it does it"), posted("R", SHARED), bind="R"),
    {"race": {"takers": ["ada", "bo", "cy", "dee"], "args": act("board take", "{R}")},
     "winnerText": took("R"), "loserText": taken_by("R", "{winner}")},
    ok("cy", act("board"), board()),
]})

# 12. The tool's own argument rules, before the server (drivers/claude/src/bus-sender.ts notesArgs, 24-34).
ARGS = "drivers/claude/src/bus-sender.ts:24-34"
scenarios.append({"name": "argument-refusals", "cite": [ARGS], "steps": [
    err("ada", {"action": "board read"}, "Give the id with board read."),
    err("ada", {"action": "board save"}, "Give the id with board save."),
    err("ada", {"action": "board take"}, "Give the id with board take."),
    err("ada", {"action": "board", "id": "nb-1"}, "board takes no id."),
    err("ada", {"action": "board post", "text": "x", "id": "nb-1"}, "board post takes no id."),
    err("ada", {"action": "board take", "id": "nb-x1"}, "Give an id as scheduled or board lists it (nw-… or nb-…)."),
    err("ada", {"action": "board post"}, "Give the note's text."),
    err("ada", {"action": "board all", "text": "x"}, "board all takes no text."),
    err("ada", {"action": "board", "to": "bo"}, "Only board post takes to and attach."),
    err("ada", {"action": "board read", "id": "nb-1", "attach": ["a"]}, "Only board post takes to and attach."),
    err("ada", {"action": "board take", "id": "nb-1", "name": "x"}, "Only board save takes name."),
    err("ada", {"action": "board post", "text": "x", "name": "x"}, "Only board save takes name."),
    err("ada", {"action": "board", "taking": "open"}, "board takes no taking, on or off."),
]})

doc = {
    "source": "release v1.0.80 (6f6b54693); lines cited at nexus main 01058c7a5 (release 1.0.73)",
    "ais": ["ada", "bo", "cy", "dee"],
    "placeholders": {"{T}": "^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$",
                     "id": "^nb-[0-9a-f]{16}-[1-9][0-9]*$"},
    "bindPattern": "^Posted (nb-[^ ]+) on ",
    # drivers/rpc/nexus_rpc/tools.json 209-289: what tools/list must offer for these verbs.
    "schema": {"tool": "nexus_bus_status",
               "actions": ["board", "board all", "board post", "board read", "board save", "board take"],
               "properties": ["id", "text", "to", "attach", "name"],
               "attachMaxItems": 20},
    "scenarios": scenarios,
}
json.dump(doc, sys.stdout, ensure_ascii=False, indent=1)
sys.stdout.write("\n")
