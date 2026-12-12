"""S1 nexus-config typed value & pin declarations."""

load("testing.star", "assert_eq", "assert_fails", "assert_true")

VALID_PIN_TYPES = ("str", "int", "bool", "float", "list", "dict")

def _is_num(val):
    return type(val) in ("int", "float")

def _is_nan(val):
    return type(val) == "float" and str(val).lower() == "nan"

def _is_finite_num(val):
    if not _is_num(val):
        return False
    if type(val) == "float" and str(val).lower() in ("nan", "inf", "-inf", "+inf"):
        return False
    return True

def _matches_pin_type(val, pin_type):
    t = type(val)
    if pin_type == "str":
        return t == "string"
    if pin_type == "int":
        return t == "int"
    if pin_type == "bool":
        return t == "bool"
    if pin_type == "float":
        return t == "float" or t == "int"
    if pin_type == "list":
        return t == "list"
    if pin_type == "dict":
        return t == "dict"
    return False

def pin_spec(pin_type, value, min = None, max = None, choices = None, immutable = False):
    if type(pin_type) != "string" or pin_type not in VALID_PIN_TYPES:
        fail("invalid pin type: " + repr(pin_type))
    if not _matches_pin_type(value, pin_type):
        fail("pin value {} does not match type {}".format(repr(value), pin_type))
    if type(value) == "float" and _is_nan(value):
        fail("pin float value must not be NaN")
    if min != None or max != None:
        if pin_type not in ("int", "float"):
            fail("min/max bounds are only valid for int/float pins")
        if min != None and not _is_finite_num(min):
            fail("pin min bound must be finite int or float")
        if max != None and not _is_finite_num(max):
            fail("pin max bound must be finite int or float")
        if min != None and max != None and min > max:
            fail("pin min bound {} above max {}".format(repr(min), repr(max)))
        if min != None and value < min:
            fail("pin value {} below min {}".format(repr(value), repr(min)))
        if max != None and value > max:
            fail("pin value {} above max {}".format(repr(value), repr(max)))
    if choices != None:
        if type(choices) not in ("list", "tuple"):
            fail("pin choices must be a list or tuple")
        if value not in choices:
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
    if type(spec) != "dict":
        return {"ok": False, "error": "pin spec must be a dict"}
    pin_type = spec.get("type")
    if type(pin_type) != "string" or pin_type not in VALID_PIN_TYPES:
        return {"ok": False, "error": "invalid pin spec type"}
    if not _matches_pin_type(candidate, pin_type):
        return {"ok": False, "error": "expected " + pin_type}
    if type(candidate) == "float" and _is_nan(candidate):
        return {"ok": False, "error": "NaN not allowed"}
    if "min" in spec:
        lo = spec["min"]
        if not _is_finite_num(lo) or pin_type not in ("int", "float"):
            return {"ok": False, "error": "invalid min bound"}
        if candidate < lo:
            return {"ok": False, "error": "below min"}
    if "max" in spec:
        hi = spec["max"]
        if not _is_finite_num(hi) or pin_type not in ("int", "float"):
            return {"ok": False, "error": "invalid max bound"}
        if candidate > hi:
            return {"ok": False, "error": "above max"}
    if "choices" in spec:
        choices = spec["choices"]
        if type(choices) not in ("list", "tuple"):
            return {"ok": False, "error": "invalid choices spec"}
        if candidate not in choices:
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
    assert_fails(lambda: pin_spec([], 1), "invalid pin type")
    assert_fails(lambda: pin_spec("str", "a", min = 1), "only valid for int/float")
    assert_fails(lambda: pin_spec("int", 5, min = 10, max = 1), "above max")
    assert_fails(lambda: pin_spec("int", 1, choices = 42), "list or tuple")
    assert_fails(validate_pin_value("not-a-dict", 1), "must be a dict")
    assert_fails(validate_pin_value({"type": "int", "min": "bad"}, 1), "invalid min bound")
    assert_fails(validate_pin_value({"type": "float", "min": 0.0, "max": 1.0}, float("nan")), "NaN")
    assert_fails(lambda: pin_spec("float", float("nan")), "NaN")
