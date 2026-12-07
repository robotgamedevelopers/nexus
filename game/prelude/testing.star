"""S1 standard self-test helpers."""

def assert_true(cond, msg = "expected condition to be True"):
    if not cond:
        fail(msg)

def assert_false(cond, msg = "expected condition to be False"):
    if cond:
        fail(msg)

def assert_eq(actual, expected, msg = ""):
    if actual != expected:
        prefix = (msg + ": ") if msg else ""
        fail("{}expected {}, got {}".format(prefix, repr(expected), repr(actual)))

def assert_ne(actual, unexpected, msg = ""):
    if actual == unexpected:
        prefix = (msg + ": ") if msg else ""
        fail("{}expected value != {}".format(prefix, repr(unexpected)))

def assert_in(needle, haystack, msg = ""):
    if needle not in haystack:
        prefix = (msg + ": ") if msg else ""
        fail("{}expected {} to contain {}".format(prefix, repr(haystack), repr(needle)))

def assert_fails(target, expected_substr = ""):
    """Verify either a callable raises an error or a result dict has ok == False."""
    if type(target) == "dict":
        if target.get("ok", True):
            fail("expected failed result dict, got ok=True")
        if expected_substr:
            err = str(target.get("error", target.get("reason", "")))
            if expected_substr not in err:
                fail("expected error containing {}, got {}".format(
                    repr(expected_substr), repr(err)
                ))
        return
    __test_expect_fail(target, expected_substr)

def test_testing_assertions():
    assert_true(1 + 1 == 2)
    assert_false(False)
    assert_eq({"a": 1, "b": [2, 3]}, {"a": 1, "b": [2, 3]})
    assert_ne(10, 20)
    assert_in("ok", ["pending", "ok"])
    assert_fails(lambda: fail("intentional boom"), "intentional")
    assert_fails({"ok": False, "error": "bad input"}, "bad")
