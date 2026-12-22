"""Words for what the bus tells the person about its own records (row 3.5).

The engine calls set_aside_notice once for each commit that moves bus records into
bus.quarantine (app/engine/bus_set_aside_notice.h): records this build could not
read, either damaged or written by a newer build of nexus. It gets counts by kind,
never a record's contents, and puts the answer into the admin AI's conversation.
"""

_KINDS = [
    ("msg", "message", "messages"),
    ("wake", "timer", "timers"),
    ("board", "board note", "board notes"),
]

def _counted(tally):
    parts = []
    for kind, one, many in _KINDS:
        n = tally.get(kind, 0)
        if n == 1:
            parts.append("1 " + one)
        elif n > 1:
            parts.append(str(n) + " " + many)
    if len(parts) <= 1:
        return "".join(parts)
    return ", ".join(parts[:-1]) + " and " + parts[-1]

def set_aside_notice(moved):
    newer = _counted(moved.get("newer", {}))
    corrupt = _counted(moved.get("corrupt", {}))
    said = []
    if newer:
        said.append(newer + " written by a newer build of nexus")
    if corrupt:
        said.append(corrupt + " that could not be read (damaged, or a fault in this build)")
    if not said:
        return ""
    return ("nexus set aside " + "; and ".join(said) + ". They are kept as they were and not " +
            "delivered; a build that can read them brings them back.")

def test_set_aside_notice():
    newer_only = set_aside_notice({"corrupt": {}, "newer": {"msg": 2}})
    if newer_only != ("nexus set aside 2 messages written by a newer build of nexus. They are kept as they " +
                      "were and not delivered; a build that can read them brings them back."):
        fail("newer-build notice: " + newer_only)
    both = set_aside_notice({"corrupt": {"wake": 1, "board": 3}, "newer": {"msg": 1}})
    if not both.startswith("nexus set aside 1 message written by a newer build of nexus; and 1 timer and " +
                           "3 board notes that could not be read"):
        fail("both kinds notice: " + both)
    three = _counted({"msg": 1, "wake": 2, "board": 1})
    if three != "1 message, 2 timers and 1 board note":
        fail("three kinds: " + three)
    if set_aside_notice({"corrupt": {}, "newer": {}}) != "":
        fail("nothing moved says nothing")
