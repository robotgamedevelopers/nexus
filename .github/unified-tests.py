#!/usr/bin/env python3
"""Every test the unified v2 build registers runs in a pull request, unless it is labelled nightly.

v2-unified.yml's Linux legs configure the unified build (core, app, scripts; `cmake -S .`) and run every test of it not
labelled `nightly` (`ctest -LE '^nightly$'`, no name list). This script is the guard that keeps it so: after the run it
reads what the build registers (`ctest --show-only=json-v1`) and what ran (ctest's `--output-junit` file), and fails
when a registered test that is not labelled nightly did not run (absent from the run, or there as disabled or not
run). A name list, a label filter or a split that drops a test fails here, by name: the hole found on #2143, where
app_ui_tool_test's Starlark half ran in no pull-request job because v2-unified ran a fixed list, cannot reopen.

Two more holes are closed by .github/unified-tests.txt, beside this script:
  nightly NAME   the tests that may carry the label nightly, by name. A test labelled nightly that is not listed is
                 refused: the label is not a way out of the pull request (v2's nightly runs on no schedule), and adding
                 one is a visible change to that file.
  floor N        the fewest tests not labelled nightly the build may register. The guard compares the build with
                 itself, so it cannot see a test the configure did not register (a layer's <LAYER>_TESTS left OFF in a
                 persistent build directory's cache, say); below the floor is refused. Raising it is a one-line change.

  python3 -I .github/unified-tests.py list BUILD         every registered test, one line each, with its labels and
                                                         whether a pull request runs it (pr) or the nightly (nightly)
  python3 -I .github/unified-tests.py check BUILD JUNIT  exits 1 naming each non-nightly test of BUILD that JUNIT does
                                                         not show as run; exits 1 too when BUILD registers none
  python3 -I .github/unified-tests.py check-files TESTS_JSON JUNIT   the same, from a saved --show-only=json-v1 file
  python3 -I .github/unified-tests.py --selftest         the planted cases (tests/ci/unified-tests/<case>/tests.json
                                                         and junit.xml, with tests/ci/unified-tests/policy.txt as the
                                                         list and floor): good passes, every other case is refused
"""
import json
import os
import subprocess
import sys
import xml.etree.ElementTree as ET

NIGHTLY = "nightly"
PLANTED = os.path.join("tests", "ci", "unified-tests")
POLICY = os.path.join(os.path.dirname(os.path.abspath(__file__)), "unified-tests.txt")
# case -> the words its refusal must carry
REFUSED = {
    "missing": "app_ui_tool_test",
    "disabled": "app_ui_tool_test",
    "notrun": "app_ui_tool_test",
    "none-registered": "registers no test",
    "junit-unreadable": "cannot read",
    "junit-missing": "No such file",
    "nightly-unlisted": "core_new_slow_test",
    "below-floor": "below the floor",
}


def policy(text):
    """(floor, nightly names) from unified-tests.txt."""
    floor, names = None, set()
    for raw in text.splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        key, _, value = line.partition(" ")
        if key == "floor" and value.strip().isdigit():
            floor = int(value)
        elif key == "nightly" and value.strip():
            names.add(value.strip())
        else:
            raise ValueError(f"unified-tests.txt: cannot read the line {raw!r}")
    if floor is None:
        raise ValueError("unified-tests.txt: no floor line")
    return floor, names


def registered(tests_json):
    """[(name, labels)] from ctest --show-only=json-v1."""
    out = []
    for t in json.loads(tests_json).get("tests", []):
        labels = []
        for p in t.get("properties") or []:
            if p.get("name") == "LABELS":
                labels = list(p.get("value") or [])
        out.append((t["name"], labels))
    return out


def ran(junit_text):
    """The names of the tests the junit file shows as run (passed or failed: a failure ran, and fails the job anyway)."""
    root = ET.fromstring(junit_text)
    names = set()
    for case in root.iter("testcase"):
        status = (case.get("status") or "run").lower()
        if status in ("disabled", "notrun", "not run", "skipped"):
            continue
        if case.find("skipped") is not None:
            continue
        names.add(case.get("name"))
    return names


def judge(tests_json, junit_text, rules, junit_error=None):
    """(ok, lines): every refusal, or one line saying what was checked. rules is (floor, nightly names); junit_error is
    the reason the junit file could not be read, when it could not."""
    floor, allowed = rules
    tests = registered(tests_json)
    want = sorted(n for n, labels in tests if NIGHTLY not in labels)
    nightly = sorted(n for n, labels in tests if NIGHTLY in labels)
    bad = []
    if not want:
        bad.append(f"the build registers no test that is not labelled {NIGHTLY} ({len(tests)} registered in all): the "
                   f"configure is not the unified build")
    elif len(want) < floor:
        bad.append(f"the build registers {len(want)} tests not labelled {NIGHTLY}, below the floor of {floor} in "
                   f".github/unified-tests.txt: a configure that leaves tests out (a layer's <LAYER>_TESTS cached OFF, "
                   f"say) is not the whole build; lower the floor there only when tests were removed on purpose")
    unlisted = [n for n in nightly if n not in allowed]
    if unlisted:
        bad.append(f"{len(unlisted)} test(s) labelled {NIGHTLY} are not on the nightly list in .github/unified-tests.txt, "
                   f"and the label does not take a test out of the pull request: " + ", ".join(unlisted))
    if junit_error is not None:
        bad.append(f"cannot read the junit file ({junit_error}): no proof any test ran")
    else:
        try:
            got = ran(junit_text)
        except ET.ParseError as e:
            bad.append(f"cannot read the junit file ({e}): no proof any test ran")
            got = None
        if got is not None:
            missing = [n for n in want if n not in got]
            if missing:
                bad.append(f"{len(missing)} of the {len(want)} tests the unified build registers (not labelled "
                           f"{NIGHTLY}) ran in no pull-request job here; every one runs (ctest -LE '^nightly$', no name "
                           f"list):\n" + "\n".join(f"  did not run: {n}" for n in missing))
    if bad:
        return False, [f"::error title=unified tests::{b}" for b in bad]
    return True, [f"unified tests: all {len(want)} registered tests not labelled {NIGHTLY} ran (floor {floor}; "
                  f"{len(nightly)} labelled {NIGHTLY}, each on the nightly list)"]


def ctest_json(build):
    return subprocess.run(["ctest", "--test-dir", build, "--show-only=json-v1"], check=True,
                          capture_output=True, text=True).stdout


def read(path):
    with open(path) as f:
        return f.read()


def read_junit(path):
    """(text, None), or (None, the OSError's own text) when the file cannot be read."""
    try:
        return read(path), None
    except OSError as e:
        return None, str(e)


def selftest():
    bad = 0
    rules = policy(read(os.path.join(PLANTED, "policy.txt")))
    cases = sorted(c for c in os.listdir(PLANTED) if os.path.isdir(os.path.join(PLANTED, c)))
    for case in cases:
        d = os.path.join(PLANTED, case)
        junit, error = read_junit(os.path.join(d, "junit.xml"))
        ok, lines = judge(read(os.path.join(d, "tests.json")), junit, rules, error)
        text = "\n".join(lines)
        if case == "good":
            if ok:
                print(f"unified-tests, good: passes, as planted ({lines[0]})")
            else:
                print("::error title=unified-tests self-test::the good case was refused"); print(text); bad = 1
        elif case in REFUSED:
            if ok or REFUSED[case] not in text:
                print(f"::error title=unified-tests self-test::the {case} case was not refused as planted"); print(text)
                bad = 1
            else:
                print(f"unified-tests, {case}: refused, as planted ({lines[0].split('::', 2)[-1][:100]})")
        else:
            print(f"::error title=unified-tests self-test::planted case {case} has no expected refusal here"); bad = 1
    for case in ["good"] + sorted(REFUSED):
        if case not in cases:
            print(f"::error title=unified-tests self-test::planted case {case} is missing from {PLANTED}"); bad = 1
    return bad


def main(argv):
    if argv[1:] == ["--selftest"]:
        return selftest()
    if len(argv) == 3 and argv[1] == "list":
        tests = registered(ctest_json(argv[2]))
        for name, labels in tests:
            tier = NIGHTLY if NIGHTLY in labels else "pr"
            print(f"unified-test\t{tier}\t{name}\t{';'.join(labels) or '-'}")
        print(f"unified tests: {len(tests)} registered, {sum(1 for _, l in tests if NIGHTLY not in l)} run in a pull "
              f"request, {sum(1 for _, l in tests if NIGHTLY in l)} labelled {NIGHTLY}")
        return 0
    if len(argv) == 4 and argv[1] in ("check", "check-files"):
        tests_json = ctest_json(argv[2]) if argv[1] == "check" else read(argv[2])
        junit, error = read_junit(argv[3])
        ok, lines = judge(tests_json, junit, policy(read(POLICY)), error)
        print("\n".join(lines))
        return 0 if ok else 1
    sys.exit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
