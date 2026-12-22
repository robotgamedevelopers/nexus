#!/usr/bin/env python3
"""Every test the unified v2 build registers runs in a pull request, unless it is labelled nightly.

v2-unified.yml's Linux legs configure the unified build (core, app, scripts; `cmake -S .`) and run every test of it not
labelled `nightly` (`ctest -LE '^nightly$'`, no name list). This script is the guard that keeps it so: after the run it
reads what the build registers (`ctest --show-only=json-v1`) and what ran (ctest's `--output-junit` file), and fails
when a registered test that is not labelled nightly did not run (absent from the run, or there as disabled or not
run). A name list, a label filter or a split that drops a test fails here, by name: the hole found on #2143, where
app_ui_tool_test's Starlark half ran in no pull-request job because v2-unified ran a fixed list, cannot reopen.

  python3 -I .github/unified-tests.py list BUILD         every registered test, one line each, with its labels and
                                                         whether a pull request runs it (pr) or the nightly (nightly)
  python3 -I .github/unified-tests.py check BUILD JUNIT  exits 1 naming each non-nightly test of BUILD that JUNIT does
                                                         not show as run; exits 1 too when BUILD registers none
  python3 -I .github/unified-tests.py check-files TESTS_JSON JUNIT   the same, from a saved --show-only=json-v1 file
  python3 -I .github/unified-tests.py --selftest         the planted cases (tests/ci/unified-tests/<case>/tests.json
                                                         and junit.xml): good passes, every other case is refused
"""
import json
import os
import subprocess
import sys
import xml.etree.ElementTree as ET

NIGHTLY = "nightly"
PLANTED = os.path.join("tests", "ci", "unified-tests")
# case -> the words its refusal must carry
REFUSED = {
    "missing": "app_ui_tool_test",
    "disabled": "app_ui_tool_test",
    "notrun": "app_ui_tool_test",
    "none-registered": "registers no test",
    "junit-unreadable": "cannot read",
}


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


def judge(tests_json, junit_text):
    """(ok, lines): the refusal lines, or one line saying what was checked."""
    tests = registered(tests_json)
    want = sorted(n for n, labels in tests if NIGHTLY not in labels)
    if not want:
        return False, [f"::error title=unified tests::the build registers no test that is not labelled {NIGHTLY} "
                       f"({len(tests)} registered in all): the configure is not the unified build"]
    try:
        got = ran(junit_text)
    except ET.ParseError as e:
        return False, [f"::error title=unified tests::cannot read the junit file ({e}): no proof any test ran"]
    missing = [n for n in want if n not in got]
    if missing:
        lines = [f"::error title=unified tests::{len(missing)} of the {len(want)} tests the unified build registers "
                 f"(not labelled {NIGHTLY}) ran in no pull-request job here: run every one (ctest -LE '^nightly$', no "
                 f"name list), or label it {NIGHTLY} in its CMakeLists.txt if it belongs in the nightly"]
        lines += [f"  did not run: {n}" for n in missing]
        return False, lines
    nightly = len(tests) - len(want)
    return True, [f"unified tests: all {len(want)} registered tests not labelled {NIGHTLY} ran "
                  f"({nightly} labelled {NIGHTLY} are the nightly's)"]


def ctest_json(build):
    return subprocess.run(["ctest", "--test-dir", build, "--show-only=json-v1"], check=True,
                          capture_output=True, text=True).stdout


def read(path):
    with open(path) as f:
        return f.read()


def selftest():
    bad = 0
    cases = sorted(c for c in os.listdir(PLANTED) if os.path.isdir(os.path.join(PLANTED, c)))
    for case in cases:
        d = os.path.join(PLANTED, case)
        ok, lines = judge(read(os.path.join(d, "tests.json")), read(os.path.join(d, "junit.xml")))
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
        try:
            junit = read(argv[3])
        except OSError as e:
            junit = f"<unreadable {e}"
        ok, lines = judge(tests_json, junit)
        print("\n".join(lines))
        return 0 if ok else 1
    sys.exit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
