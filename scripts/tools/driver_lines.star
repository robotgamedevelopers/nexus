"""What a driver says to the AI it runs, in its turn: every word here, none in C++.

muse_stuck_line: the one line a Muse AI gets, once a host, when a sub-agent spawn of its own failed with Muse's
admission conflict (app/drivers/muse_spawns.h; app/engine/muse_stuck_line.cpp steers it into the turn). Ported from
v1's drivers/rpc/nexus_rpc/spawn_slots.py stuck_line (main at e83970d9a, #2149): what was seen, that Muse does not
release the slot, and what to do. It names no cause the driver did not see (no checkpoint, no resume), and never says
to try again.

Nothing here is exported: the engine calls it (StarlarkHost::call), and no AI may (starlark.call refuses it).
"""

def muse_stuck_line(conflict, limit):
    """conflict: Muse's error text, as the driver matched it; limit: Muse's execution slots (agents.execution_capacity,
    the root's own among them)."""
    return ("A sub-agent spawn of yours failed with Muse's error \"" + conflict + "\". Muse does not release the " +
            "slot a spawn that fails this way holds, so each one leaves one fewer of its " + str(limit) +
            " for good. Stop spawning sub-agents in this conversation, and ask the person for a fresh session.")

def test_muse_stuck_line():
    conflict = "owner attempt predecessor conflicts with the durable admission"
    line = muse_stuck_line(conflict, 64)
    for want in ["\"" + conflict + "\"", "Muse does not release the slot", "one fewer of its 64",
                 "Stop spawning sub-agents", "ask the person for a fresh session"]:
        if want not in line:
            fail("the stuck line must say " + repr(want) + ": " + line)

    # No instruction to retry, and no cause the driver did not see.
    for word in ["again", "retry", "checkpoint", "resumed", "may"]:
        if word in line:
            fail("the stuck line must not say " + repr(word) + ": " + line)
    if "one fewer of its 8 " not in muse_stuck_line(conflict, 8):
        fail("the stuck line names the slots it is given")
