"""When a session wants the person (app/engine/attention_facts.h): v1.0.80's policy value attention.long_turn_seconds."""

__exports__ = ("long_turn_seconds",)

def long_turn_seconds():
    """A turn that ran at least this long marks its session when it ends; 0: no turn counts as long."""
    return 120

def test_long_turn_seconds():
    if long_turn_seconds() != 120:
        fail("v1 marks a turn of two minutes")
