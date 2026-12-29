"""What nexus says when a session is archived or loaded (v1.0.80 src/sync/hub.cpp Hub::loadSession)."""

UNSENT = "Not sent: these prompts were waiting when this session was archived; send again any you still want:"

def unsent_heading():
    """The line over the prompts that waited in an archived session, each after it on a line of its own."""
    return UNSENT

def test_unsent_heading():
    if not unsent_heading().endswith(":"):
        fail("the prompts follow it")
