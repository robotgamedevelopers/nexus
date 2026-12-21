"""S1 TLC & audit trace emission helpers."""

load("testing.star", "assert_eq", "assert_fails", "assert_true")

def transition_record(op, state_fields = {}):
    if type(op) != "string" or not op:
        fail("trace op must be a non-empty string")
    if type(state_fields) != "dict":
        fail("state_fields must be a dict")
    fields = dict(state_fields)
    fields["op"] = op
    return fields

def emit_transition(action, fields = {}):
    if type(action) != "string" or not action:
        fail("trace action must be a non-empty string")
    if type(fields) != "dict":
        fail("trace fields must be a dict")
    return trace.emit(action, fields)

def emit_checkpoint(layer, phase, extra = {}):
    payload = dict(extra)
    payload["layer"] = layer
    payload["phase"] = phase
    return emit_transition("checkpoint", payload)

def test_trace_helpers():
    rec = transition_record("activate", {"generation": 1, "has_live": True})
    assert_eq(rec["op"], "activate")
    assert_eq(rec["generation"], 1)
    assert_true(emit_transition("begin_reload", {"bundle": 1}))
    assert_true(emit_checkpoint("S1", "self_test", {"ok": True}))
    assert_fails(lambda: transition_record("", {}), "non-empty")
