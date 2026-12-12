"""Cross-check the shipped UI profile against production reads and behavioral tests."""
import functools
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
# Dictionaries of user-supplied names, keys, etc. are one control. Fixed records
# have one row per field. New sections are UI until classified otherwise.
NON_UI = set("""account_default auto_accounts process_wall housekeeping attention
    credits server_limits harness_updates merge take_queue driver_messages""".split())
RECORDS = set("""ui_style ui_colors ui_text ui_keys ui_flags ui_fonts ui_scroll
    prompt_style tab_style transcript_style transcript_style.compaction
    transcript_style.hide_mode transcript_style.find message_card account_menu sounds overlay_hotkey
    clock quote_style close_session""".split())


def settings(config, prefix=""):
    for name, value in config.items():
        key = prefix + name
        if key in RECORDS:
            yield from settings(value, key + ".")
        elif key not in NON_UI:
            yield key


@functools.lru_cache(None)
def code(path):
    text = (ROOT / path).read_text(encoding="utf-8")
    if path.endswith(".star"):
        return re.sub(r"(?m)^\s*#.*$", "", text)
    return re.sub(r"//[^\n]*|/\*[\s\S]*?\*/", "", text)


def errors(profile, rows, read=code):
    @functools.lru_cache(None)
    def definitions(path):
        # A call, a forward declaration or a stale case label cannot stand in
        # for the body of the C++ test.
        return set(re.findall(r"\b(?:void|int|bool|auto)\s+(\w+)\s*\([^;{}]*\)\s*\{", read(path)))

    expected, seen = set(settings(profile)), set()
    for where, line in rows:
        fields = line.split("\t")
        if len(fields) != 4 or not all(fields):
            yield f"{where}: expected key, file, read expression and test#function"
            continue
        key, path, expression, test = fields
        label = f"{where}: {key}"
        if key in seen:
            yield f"{label}: duplicate setting"
        seen.add(key)
        if key not in expected:
            yield f"{label}: missing from shipped profile"
        test_path, _, symbol = test.partition("#")
        if (not path.startswith(("src/", "policy/rules/")) or ".." in Path(path).parts
                or not test_path.startswith("tests/") or ".." in Path(test_path).parts):
            yield f"{label}: need a production file and a test"
            continue
        try:
            if not re.search(re.escape(expression) + r"(?!\w)", read(path)):
                yield f"{label}: missing read {expression!r} in {path}"
            if symbol not in definitions(test_path):
                yield f"{label}: missing test {test}"
        except OSError as error:
            yield f"{label}: {error}"
    for key in sorted(expected - seen):
        yield f"{key}: missing consumer and behavioral test"


def self_test():
    profile = {"ui_style": {"width": 5}}
    row = ("sample", "ui_style.width\tsrc/a.cpp\tm.width\ttests/a.cpp#draw")
    files = {"src/a.cpp": "return m.width;", "tests/a.cpp": "void draw() {}"}
    assert not list(errors(profile, [row], files.get))
    for rows in ([], [row, row]):
        assert list(errors(profile, rows, files.get))
    assert list(errors({}, [row], files.get))
    for file, replacement in (("src/a.cpp", "return m.width_extra;"), ("tests/a.cpp", "void draw(); void redraw() { draw(); }")):
        assert list(errors(profile, [row], {**files, file: replacement}.get))


if __name__ == "__main__":
    self_test()
    config = json.loads((ROOT / "policy/rules/config.json").read_text(encoding="utf-8"))
    entries = ((f"{file.name}:{n}", line) for file in sorted(HERE.glob("*.tsv"))
               for n, line in enumerate(file.read_text(encoding="utf-8").splitlines(), 1))
    failures = list(errors(config, entries))
    if failures:
        sys.exit("\n".join(failures))
    print(f"{len(list(settings(config)))} shipped UI settings with consumer and test references")
