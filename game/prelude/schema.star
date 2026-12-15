"""S1 typed record schemas and additive-only evolution guards."""

load("testing.star", "assert_eq", "assert_fails", "assert_false", "assert_true")

VALID_FIELD_TYPES = ("str", "int", "bool", "float", "list", "dict", "secret_ref", "any")

def _is_finite_float(val):
    # starlark-rust evaluates NaN == NaN as True, so test trichotomy against 0.0 and (val - val) == 0.0.
    return (val == 0.0 or val < 0.0 or val > 0.0) and ((val - val) == 0.0)

def _matches_type(val, field_type):
    if field_type == "any":
        return True
    t = type(val)
    if field_type == "str":
        return t == "string"
    if field_type == "int":
        return t == "int"
    if field_type == "bool":
        return t == "bool"
    if field_type == "float":
        return t == "int" or (t == "float" and _is_finite_float(val))
    if field_type == "list":
        return t == "list"
    if field_type == "dict":
        return t == "dict"
    if field_type == "secret_ref":
        return t == "SecretRef"
    return False

def field_spec(field_type, required = True, default = None):
    if field_type not in VALID_FIELD_TYPES:
        fail("invalid schema field type: " + repr(field_type))
    if default != None and not _matches_type(default, field_type):
        fail("field default {} does not match type {}".format(repr(default), field_type))
    spec = {
        "type": field_type,
        "required": bool(required),
    }
    if default != None:
        spec["default"] = default
    return spec

def define_schema(name, fields, version = 1):
    if type(name) != "string" or not name:
        fail("schema name must be a non-empty string")
    if type(version) != "int" or version < 1:
        fail("schema version must be an int >= 1")
    if type(fields) != "dict":
        fail("schema fields must be a dict")
    for fname, fspec in fields.items():
        if type(fname) != "string" or not fname:
            fail("field name must be a non-empty string")
        if type(fspec) != "dict" or fspec.get("type", "") not in VALID_FIELD_TYPES:
            fail("field {} has invalid spec".format(fname))
    return {
        "name": name,
        "version": version,
        "fields": dict(fields),
    }

def apply_defaults(schema, record):
    if type(record) != "dict":
        fail("record must be a dict")
    out = dict(record)
    for fname, fspec in schema["fields"].items():
        if fname not in out and "default" in fspec:
            out[fname] = fspec["default"]
    return out

def validate_record(schema, record, allow_extra = False):
    if type(record) != "dict":
        return {"ok": False, "error": "record must be a dict"}
    fields = schema["fields"]
    if not allow_extra:
        for key in record.keys():
            if key not in fields:
                return {"ok": False, "error": "unknown field " + repr(key)}
    for fname, fspec in fields.items():
        if fname not in record:
            if fspec.get("required", False) and "default" not in fspec:
                return {"ok": False, "error": "missing required field " + repr(fname)}
            continue
        val = record[fname]
        if not _matches_type(val, fspec["type"]):
            return {
                "ok": False,
                "error": "field {} expected {}, got {}".format(
                    fname, fspec["type"], type(val)
                ),
            }
    return {"ok": True, "record": apply_defaults(schema, record)}

def check_additive_evolution(prev_schema, next_schema):
    if prev_schema["name"] != next_schema["name"]:
        return {"ok": False, "reason": "schema name changed"}
    if next_schema["version"] < prev_schema["version"]:
        return {"ok": False, "reason": "schema version downgraded"}
    prev_fields = prev_schema["fields"]
    next_fields = next_schema["fields"]
    for fname, old_f in prev_fields.items():
        if fname not in next_fields:
            return {"ok": False, "reason": "removed field " + fname}
        new_f = next_fields[fname]
        if new_f["type"] != old_f["type"]:
            return {"ok": False, "reason": "changed field type on " + fname}
        if not old_f.get("required", False) and new_f.get("required", False) and "default" not in new_f:
            return {"ok": False, "reason": "made optional field required without default: " + fname}
    return {"ok": True}

def assert_additive_evolution(prev_schema, next_schema):
    res = check_additive_evolution(prev_schema, next_schema)
    if not res["ok"]:
        fail("schema {} broke additive evolution: {}".format(prev_schema["name"], res["reason"]))

def test_schema_validation_and_evolution():
    v1 = define_schema("s1.test_card", {
        "id": field_spec("str", required = True),
        "weight": field_spec("int", required = False, default = 1),
    }, version = 1)
    good = validate_record(v1, {"id": "c-1"})
    assert_true(good["ok"])
    assert_eq(good["record"]["weight"], 1)

    bad_type = validate_record(v1, {"id": 99})
    assert_fails(bad_type, "expected str")
    bad_extra = validate_record(v1, {"id": "c-1", "rogue": True})
    assert_fails(bad_extra, "unknown field")

    v2_good = define_schema("s1.test_card", {
        "id": field_spec("str", required = True),
        "weight": field_spec("int", required = False, default = 1),
        "tags": field_spec("list", required = False, default = []),
    }, version = 2)
    assert_true(check_additive_evolution(v1, v2_good)["ok"])
    assert_additive_evolution(v1, v2_good)

    v2_removed = define_schema("s1.test_card", {
        "id": field_spec("str", required = True),
    }, version = 2)
    assert_false(check_additive_evolution(v1, v2_removed)["ok"])
    assert_fails(lambda: assert_additive_evolution(v1, v2_removed), "removed field")

    v2_retyped = define_schema("s1.test_card", {
        "id": field_spec("int", required = True),
        "weight": field_spec("int", required = False, default = 1),
    }, version = 2)
    assert_fails(lambda: assert_additive_evolution(v1, v2_retyped), "changed field type")

    vf = define_schema("s1.test_float", {
        "ratio": field_spec("float", required = True),
    }, version = 1)
    assert_true(validate_record(vf, {"ratio": 0.5})["ok"])
    assert_fails(validate_record(vf, {"ratio": float("nan")}), "expected float")
    assert_fails(validate_record(vf, {"ratio": float("inf")}), "expected float")
    assert_fails(validate_record(vf, {"ratio": float("-inf")}), "expected float")
    assert_fails(lambda: field_spec("float", required = False, default = float("nan")), "does not match")
