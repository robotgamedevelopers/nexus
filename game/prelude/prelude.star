"""Game Layer S1: standard prelude and core record contracts."""

load("pins.star", "pin_spec", "validate_pin_value", s1_pins = "PINS")
load(
    "schema.star",
    "assert_additive_evolution",
    "check_additive_evolution",
    "define_schema",
    "field_spec",
    "validate_record",
)
load("testing.star", "assert_eq", "assert_fails", "assert_false", "assert_in", "assert_ne", "assert_true")
load("trace.star", "emit_checkpoint", "emit_transition", "transition_record")

S1_PRELUDE_VERSION = 1

SCHEMAS = {
    "s1.audit_event": define_schema("s1.audit_event", {
        "capability": field_spec("str", required = True),
        "allowed": field_spec("bool", required = True),
        "note": field_spec("str", required = False, default = ""),
    }, version = 1),
    "s1.job_dispatch": define_schema("s1.job_dispatch", {
        "kind": field_spec("str", required = True),
        "target": field_spec("str", required = True),
        "token_ref": field_spec("secret_ref", required = False),
    }, version = 1),
}

def clamp(x, lo, hi):
    if lo > hi:
        fail("clamp bounds must satisfy lo <= hi")
    if x < lo:
        return lo
    if x > hi:
        return hi
    return x

def coalesce(*values):
    for v in values:
        if v != None:
            return v
    return None

def ok_result(value = None):
    return {"ok": True, "value": value}

def err_result(reason):
    return {"ok": False, "error": str(reason)}

def is_ok(res):
    return type(res) == "dict" and bool(res.get("ok", False))

def merge_dicts(base, overlay):
    if type(base) != "dict" or type(overlay) != "dict":
        fail("merge_dicts requires dict arguments")
    out = dict(base)
    out.update(overlay)
    return out

def test_prelude_surface():
    assert_eq(S1_PRELUDE_VERSION, 1)
    assert_eq(s1_pins["s1.prelude_version"]["value"], 1)
    assert_eq(clamp(-5, 0, 10), 0)
    assert_eq(clamp(25, 0, 10), 10)
    assert_fails(lambda: clamp(5, 10, 1), "lo <= hi")
    assert_eq(coalesce(None, None, "ready", "later"), "ready")
    assert_true(is_ok(ok_result(123)))
    assert_false(is_ok(err_result("nope")))
    assert_eq(merge_dicts({"a": 1, "b": 2}, {"b": 9, "c": 3}), {"a": 1, "b": 9, "c": 3})
    assert_fails(lambda: merge_dicts(None, {}), "requires dict")

    res = validate_record(SCHEMAS["s1.audit_event"], {"capability": "store_get", "allowed": True})
    assert_true(res["ok"])
    assert_eq(res["record"]["note"], "")
    assert_in("s1.job_dispatch", SCHEMAS)
    assert_true(validate_pin_value(pin_spec("int", 5, min = 1, max = 10), 7)["ok"])
