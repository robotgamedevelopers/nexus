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

# What the server's log says of the outside message bus (app/engine/outside_bus.h), by the engine's kind for it; "" for a
# kind with nothing to say. inbox is an AI's name, or "" for what is no one inbox's.
_OUTSIDE = {
    "invalid_grant": "invalid message bus grant; use an inbox name and a loopback Redis port",
    "start_failed": "the hook could not be started: %s; retrying",
    "exited": "hook exited; check the Redis endpoint, bus credentials and inbox ownership; retrying",
    "inbox_held": "another hook holds this inbox (another nexus server, or a session outside nexus under this name); waiting for it to release",
    "bus_unavailable": "the bus is unavailable; check its Redis endpoint and credentials",
    "parked_too_old": "nova-bus here does not take --nexus-server, which the prefixed bus names need; the inbox is hooked again when nova-bus is replaced",
    "parked_mark_refused": "nova-bus refused --nexus-server: it could not read the server's mark; the inbox is hooked again when the mark changes",
    "unparked": "what the hook waited for changed; hooking it again",
    "mark_missing": "%s; no inbox is hooked until it is",
    "mark_in_place": "the server's mark is in place; the inboxes are hooked as nexus/<name>",
    "claim_held": "its hook claims the name, but each delivery to it is refused (the reason is said above), so the hook ends and is started again until a delivery is taken",
    "killed_past_release": "the hook did not end in time after it was asked to release its inbox, so it was killed; the next hook for it may wait up to 30 s for its presence to lapse",
    "invalid_envelope": "the pending message has an invalid envelope (its ids, its sender, or a subject over 1 MiB); correct the message on the bus",
    "roster_unreadable": "cannot read the message bus roster from the registry (%s); check the registry's address and password",
    "reader_not_started": "cannot start the registry reader for the message bus: %s",
    "left": "the message stays in its inbox for now: %s",
    "not_kept": "a message this server does not show could not be kept, so it stays in its inbox: %s",
    "not_placed": "a long message could not be put in a file for the AI, so it stays in its inbox: %s",
    "not_taken": "the message was not taken and stays in its inbox: %s",
    "refused_for_good": "a message this server cannot deliver was kept in bus-kept, and its recipient told: %s",
    "outbox_unreadable": "records of messages to be sent that could not be read, kept as they are: %s",
    "outbox_not_saved": "a send ended and its answer could not be saved: %s",
}

def outside_bus_line(kind, inbox, detail):
    said = _OUTSIDE.get(kind, "")
    if not said:
        return ""
    if "%s" in said:
        said = said.replace("%s", detail)
    return "message bus" + (" for " + inbox if inbox else "") + ": " + said

def test_outside_bus_line():
    held = outside_bus_line("inbox_held", "mill", "")
    if not held.startswith("message bus for mill: another hook holds this inbox"):
        fail("held inbox: " + held)
    failed = outside_bus_line("start_failed", "mill", "no such program")
    if failed != "message bus for mill: the hook could not be started: no such program; retrying":
        fail("failed start: " + failed)
    roster = outside_bus_line("roster_unreadable", "", "exit 1")
    if not roster.startswith("message bus: cannot read the message bus roster from the registry (exit 1)"):
        fail("roster: " + roster)
    if outside_bus_line("no_such_kind", "mill", "x") != "":
        fail("a kind with no words says nothing")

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
