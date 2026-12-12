"""S1 typed record schemas and additive-only evolution guards."""

load("testing.star", "assert_eq", "assert_fails", "assert_false", "assert_true")

VALID_FIELD_TYPES = ("str", "int", "bool", "float", "list", "dict", "secret_ref", "any")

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
        return t == "float" or t == "int"
    if field_type == "list":
        return t == "list"
    if field_type == "dict":
        return t == "dict"
    if field_type == "secret_ref":
        return t == "SecretRef"
    return False

def _clone_default(val, depth = 0):
    if depth >= 32:
        fail("schema default nesting exceeded")
    t = type(val)
    if t == "list":
        return [_clone_default(x, depth + 1) for x in val]
    if t == "dict":
        out = {}
        for k, v in val.items():
            out[k] = _clone_default(v, depth + 1)
        return out
    return val

def _is_valid_schema(schema):
    if type(schema) != "dict":
        return False
    if type(schema.get("name")) != "string" or not schema.get("name"):
        return False
    if type(schema.get("version")) != "int" or schema.get("version") < 1:
        return False
    if type(schema.get("fields")) != "dict":
        return False
    return True

def field_spec(field_type, required = True, default = None):
    if type(field_type) != "string" or field_type not in VALID_FIELD_TYPES:
        fail("invalid schema field type: " + repr(field_type))
    if default != None and not _matches_type(default, field_type):
        fail("field default {} does not match type {}".format(repr(default), field_type))
    spec = {
        "type": field_type,
        "required": bool(required),
    }
    if default != None:
        spec["default"] = _clone_default(default)
    return spec

def define_schema(name, fields, version = 1):
    if type(name) != "string" or not name:
        fail("schema name must be a non-empty string")
    if type(version) != "int" or version < 1:
        fail("schema version must be an int >= 1")
    if type(fields) != "dict":
        fail("schema fields must be a dict")
    copied_fields = {}
    for fname, fspec in fields.items():
        if type(fname) != "string" or not fname:
            fail("field name must be a non-empty string")
        if type(fspec) != "dict":
            fail("field {} has invalid spec".format(fname))
        ftype = fspec.get("type", "")
        if type(ftype) != "string" or ftype not in VALID_FIELD_TYPES:
            fail("field {} has invalid spec".format(fname))
        if "default" in fspec and fspec["default"] != None and not _matches_type(fspec["default"], ftype):
            fail("field {} default does not match type {}".format(fname, ftype))
        copied_fields[fname] = _clone_default(fspec)
    return {
        "name": name,
        "version": version,
        "fields": copied_fields,
    }

def apply_defaults(schema, record):
    if not _is_valid_schema(schema):
        fail("invalid schema")
    if type(record) != "dict":
        fail("record must be a dict")
    out = dict(record)
    for fname, fspec in schema["fields"].items():
        if fname not in out and "default" in fspec:
            out[fname] = _clone_default(fspec["default"])
    return out

def validate_record(schema, record, allow_extra = False):
    if not _is_valid_schema(schema):
        return {"ok": False, "error": "invalid schema"}
    if type(record) != "dict":
        return {"ok": False, "error": "record must be a dict"}
    fields = schema["fields"]
    if not allow_extra:
        for key in record.keys():
            if key not in fields:
                return {"ok": False, "error": "unknown field " + repr(key)}
    for fname, fspec in fields.items():
        if type(fspec) != "dict" or type(fspec.get("type")) != "string":
            return {"ok": False, "error": "invalid field spec for " + repr(fname)}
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
    if not _is_valid_schema(prev_schema) or not _is_valid_schema(next_schema):
        return {"ok": False, "reason": "invalid schema descriptor"}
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
        if type(old_f) != "dict" or type(new_f) != "dict":
            return {"ok": False, "reason": "invalid field spec on " + fname}
        if new_f.get("type") != old_f.get("type"):
            return {"ok": False, "reason": "changed field type on " + fname}
        if not old_f.get("required", False) and new_f.get("required", False) and "default" not in new_f:
            return {"ok": False, "reason": "made optional field required without default: " + fname}
    return {"ok": True}

def assert_additive_evolution(prev_schema, next_schema):
    res = check_additive_evolution(prev_schema, next_schema)
    if not res["ok"]:
        name = prev_schema.get("name", "<invalid>") if type(prev_schema) == "dict" else "<invalid>"
        fail("schema {} broke additive evolution: {}".format(name, res["reason"]))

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

    # Mutable default isolation: mutating one validated record must not leak into subsequent defaults.
    r_a = validate_record(v2_good, {"id": "a"})["record"]
    r_a["tags"].append("mutated")
    r_b = validate_record(v2_good, {"id": "b"})["record"]
    assert_eq(r_b["tags"], [])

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

    assert_fails(validate_record("not-a-schema", {}), "invalid schema")
    assert_false(check_additive_evolution(None, v2_good)["ok"])
    assert_fails(lambda: field_spec([], True), "invalid schema field type")
    assert_fails(lambda: define_schema("s1.bad", {"x": {"type": "int", "default": "wrong"}}), "does not match")
