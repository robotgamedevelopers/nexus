"""S1 nexus-config typed value & pin declarations."""

load("testing.star", "assert_eq", "assert_fails", "assert_true")

VALID_PIN_TYPES = ("str", "int", "bool", "float", "list", "dict")

def _is_finite_float(val):
    # starlark-rust evaluates NaN == NaN as True, so test trichotomy against 0.0 and (val - val) == 0.0.
    return (val == 0.0 or val < 0.0 or val > 0.0) and ((val - val) == 0.0)

def _matches_pin_type(val, pin_type):
    t = type(val)
    if pin_type == "str":
        return t == "string"
    if pin_type == "int":
        return t == "int"
    if pin_type == "bool":
        return t == "bool"
    if pin_type == "float":
        return t == "int" or (t == "float" and _is_finite_float(val))
    if pin_type == "list":
        return t == "list"
    if pin_type == "dict":
        return t == "dict"
    return False

def pin_spec(pin_type, value, min = None, max = None, choices = None, immutable = False):
    if pin_type not in VALID_PIN_TYPES:
        fail("invalid pin type: " + repr(pin_type))
    if not _matches_pin_type(value, pin_type):
        fail("pin value {} does not match type {}".format(repr(value), pin_type))
    if min != None and type(min) == "float" and not _is_finite_float(min):
        fail("pin min must be finite: " + repr(min))
    if max != None and type(max) == "float" and not _is_finite_float(max):
        fail("pin max must be finite: " + repr(max))
    if min != None and value < min:
        fail("pin value {} below min {}".format(repr(value), repr(min)))
    if max != None and value > max:
        fail("pin value {} above max {}".format(repr(value), repr(max)))
    if choices != None and value not in choices:
        fail("pin value {} not in choices".format(repr(value)))
    spec = {
        "type": pin_type,
        "value": value,
        "immutable": bool(immutable),
    }
    if min != None:
        spec["min"] = min
    if max != None:
        spec["max"] = max
    if choices != None:
        spec["choices"] = list(choices)
    return spec

def validate_pin_value(spec, candidate):
    if not _matches_pin_type(candidate, spec["type"]):
        return {"ok": False, "error": "expected " + spec["type"]}
    if "min" in spec and candidate < spec["min"]:
        return {"ok": False, "error": "below min"}
    if "max" in spec and candidate > spec["max"]:
        return {"ok": False, "error": "above max"}
    if "choices" in spec and candidate not in spec["choices"]:
        return {"ok": False, "error": "not in choices"}
    return {"ok": True, "value": candidate}

PINS = {
    "s1.prelude_version": pin_spec("int", 1, min = 1, immutable = True),
    "s1.max_policy_steps": pin_spec("int", 100000, min = 100, max = 10000000),
    "s1.trace_format": pin_spec("str", "ndjson", choices = ["ndjson", "tla"]),
}

def test_pin_declarations():
    p = PINS["s1.max_policy_steps"]
    assert_true(validate_pin_value(p, 5000)["ok"])
    assert_fails(validate_pin_value(p, 5), "below min")
    assert_fails(validate_pin_value(PINS["s1.trace_format"], "xml"), "not in choices")
    assert_fails(lambda: pin_spec("int", "wrong"), "does not match")
    fp = pin_spec("float", 1.5, min = 0.0, max = 10.0)
    assert_true(validate_pin_value(fp, 2.5)["ok"])
    assert_fails(validate_pin_value(fp, float("nan")), "expected float")
    assert_fails(validate_pin_value(fp, float("inf")), "expected float")
    assert_fails(validate_pin_value(fp, float("-inf")), "expected float")
    assert_fails(lambda: pin_spec("float", float("nan"), min = 0.0, max = 10.0), "does not match")
    assert_fails(lambda: pin_spec("float", float("inf"), min = 0.0, max = 10.0), "does not match")
