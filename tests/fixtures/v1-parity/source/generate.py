#!/usr/bin/env python3
"""Writes cases.json: v1's nexus_source behaviour as data, for the v2 parity test
(tests/behaviour/v1-parity/source). Every want/error below is what v1 itself answers: the generator runs v1's
own implementation (drivers/rpc/nexus_rpc/house_tool.py, which answers the shared corpus word for word with the
Claude driver's drivers/claude/src/house.ts) on a source folder built as the shared corpus builds it, then applies
each case's setup. Cases v1's Python driver cannot answer (the grep timeout lives only in house.ts) are written by
hand from house.ts and marked "from": "house.ts".

Run from the repository root:  python3 -I tests/fixtures/v1-parity/source/generate.py
It checks the shared corpus against v1 first and refuses to write if v1 disagrees with it. No network, no secrets:
temp folders only.
"""
import json
import os
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "drivers" / "rpc"))
from nexus_rpc import house_tool  # noqa: E402  (v1's implementation, unchanged)

SHARED = json.loads((ROOT / "tests" / "driver" / "tool_cases.json").read_text())["source"]
TOOLS = json.loads((ROOT / "drivers" / "rpc" / "nexus_rpc" / "tools.json").read_text())
SERVER = SHARED["server"]
EXACT_MAX = 64 * 1024  # a longer answer is kept as its shape (lines, bytes, head, tail)

# Arguments the v1 input schema (tools.json "nexus_source") already excludes: through MCP the call is refused
# before the handler, so only "an error" is required there; the handler's own wording is still recorded.
SHARED_SCHEMA_EXCLUDED = ["read more than 2000 lines is refused"]


def make_source(tmp):
    """tests/driver/tool_cases.json "source"'s recipe (as drivers/rpc/test_tool_cases.py make_source)."""
    root = tmp / "source"
    shutil.copytree(ROOT / SHARED["fixture"], root)
    for name, text in SHARED["outside"].items():
        (tmp / name).write_text(text)
    for link, target in SHARED["links"].items():
        os.symlink(target, root / link)
    for name, size in SHARED["large"].items():
        (root / name).write_text("turn\n" * (size // 5 + 1))
    return root


def apply(root, ops):
    for op in ops:
        if "mkdir" in op:
            (root / op["mkdir"]).mkdir(parents=True)
        elif "unlink" in op:
            (root / op["unlink"]).unlink()
        elif "many" in op:
            d = root / op["many"]
            d.mkdir(parents=True)
            for i in range(op["count"]):
                (d / f"f{i:03d}.txt").write_text(op["text"])
        elif "write" in op:
            p = root / op["write"]
            p.parent.mkdir(parents=True, exist_ok=True)
            if "hex" in op:
                p.write_bytes(bytes.fromhex(op["hex"]))
            else:
                p.write_text(op.get("text", "") + op.get("unit", "") * op.get("count", 0) + op.get("tail", ""))
        else:
            raise SystemExit(f"unknown setup op {op}")


def binding_for(tmp, root, b):
    kind = b.get("source", "root")
    out = {k: b[k] for k in ("build", "version") if k in b}
    if kind == "root":
        out["source"] = str(root)
    elif kind == "link":
        os.symlink(root, tmp / "via")
        out["source"] = str(tmp / "via")
    elif kind == "gone":
        out["source"] = str(tmp / "gone")
    else:
        raise SystemExit(f"unknown binding {kind}")
    return out


def v1(case):
    with tempfile.TemporaryDirectory(prefix="v1src-") as t:
        tmp = Path(os.path.realpath(t))
        root = make_source(tmp)
        apply(root, case.get("setup", []))
        res = house_tool.source_call(binding_for(tmp, root, case["binding"]), case["arguments"])
        return res["isError"], res["content"][0]["text"]


DEFAULT_BINDING = {"source": "root", "build": SERVER["build"], "version": SERVER["version"]}
H = "drivers/claude/src/house.ts"
P = "drivers/rpc/nexus_rpc/house_tool.py"
T = "drivers/rpc/nexus_rpc/tools.json"

# Each: name, cites (main 01058c7a lines), arguments, optional setup / binding / schema_excluded.
SPEC = [
    # ---- dispatch and argument refusals (house.ts sourceCall 296-330) ----
    dict(name="an unknown action is refused, naming the four", cites=[f"{H}:323-324", f"{P}:259"],
         arguments={"action": "delete"}, schema_excluded=True),
    dict(name="no action at all is refused as the empty action", cites=[f"{H}:304,323-324", f"{P}:240,259"],
         arguments={}, schema_excluded=True),
    dict(name="a path that is not text is refused", cites=[f"{H}:306-307", f"{P}:243-244"],
         arguments={"action": "list", "path": 3}, schema_excluded=True),
    dict(name="offset 0 is refused", cites=[f"{H}:312-315,291-293", f"{P}:250-252"],
         arguments={"action": "read", "path": "src/turn.cpp", "offset": 0}, schema_excluded=True),
    dict(name="limit 0 is refused", cites=[f"{H}:312-315", f"{P}:250-252"],
         arguments={"action": "read", "path": "src/turn.cpp", "limit": 0}, schema_excluded=True),
    dict(name="an offset given as text is refused", cites=[f"{H}:312-315", f"{P}:250-252"],
         arguments={"action": "read", "path": "src/turn.cpp", "offset": "2"}, schema_excluded=True),
    dict(name="a fractional limit is refused", cites=[f"{H}:312-315", f"{P}:250-252"],
         arguments={"action": "read", "path": "src/turn.cpp", "limit": 1.5}, schema_excluded=True),
    dict(name="a pattern that is not text is refused", cites=[f"{H}:318-320", f"{P}:254-256"],
         arguments={"action": "grep", "pattern": 7}, schema_excluded=True),
    dict(name="an empty pattern is refused", cites=[f"{H}:214", f"{P}:192-193"],
         arguments={"action": "grep", "pattern": ""}, schema_excluded=True),
    # ---- about (house.ts 116-138) ----
    dict(name="about without a build from the server says unknown", cites=[f"{H}:131", f"{P}:122"],
         binding={"source": "root", "version": SERVER["version"]}, arguments={"action": "about"}),
    dict(name="about takes the version from NEXUS-SOURCE when the server names none", cites=[f"{H}:122-132", f"{P}:110-126"],
         setup=[{"write": "NEXUS-SOURCE", "text": "nexus-source 1\ncommit abcdefabcdefabcdefabcdefabcdefabcdefabcd\n"
                 "changes 2 files\nversion 9.9.9\nversion 1.1.1\nfiles 7\n"}],
         binding={"source": "root", "build": "77aa88bb"}, arguments={"action": "about"}),
    dict(name="the server's version wins over NEXUS-SOURCE's", cites=[f"{H}:132", f"{P}:123"],
         setup=[{"write": "NEXUS-SOURCE", "text": "version 9.9.9\n"}], arguments={"action": "about"}),
    dict(name="about says unknown for each field NEXUS-SOURCE lacks", cites=[f"{H}:133-136", f"{P}:124-126"],
         setup=[{"write": "NEXUS-SOURCE", "text": "nexus-source 1\nother thing\n"}],
         binding={"source": "root"}, arguments={"action": "about"}),
    dict(name="about without NEXUS-SOURCE is refused", cites=[f"{H}:118-122", f"{P}:110-119"],
         setup=[{"unlink": "NEXUS-SOURCE"}], arguments={"action": "about"}),
    # ---- the source folder itself (house.ts 298-304) ----
    dict(name="a source folder reached through a link is served", cites=[f"{H}:300-301", f"{P}:235-236"],
         binding={"source": "link", "build": SERVER["build"], "version": SERVER["version"]},
         arguments={"action": "list", "path": "src"}),
    dict(name="a source folder that is gone is refused", cites=[f"{H}:302-304", f"{P}:237-239"],
         binding={"source": "gone", "build": SERVER["build"], "version": SERVER["version"]},
         arguments={"action": "list"}),
    # ---- list (house.ts 140-155) ----
    dict(name="an empty directory says so", cites=[f"{H}:154", f"{P}:142"],
         setup=[{"mkdir": "empty"}], arguments={"action": "list", "path": "empty"}),
    dict(name="list sorts by bytes: capitals first, directories marked", cites=[f"{H}:144-152", f"{P}:135-140"],
         setup=[{"mkdir": "mix/b"}, {"write": "mix/Z.txt", "text": "z\n"}, {"write": "mix/a.txt", "text": "a\n"},
                {"write": "mix/_u", "text": ""}],
         arguments={"action": "list", "path": "mix"}),
    dict(name="list a link to a file inside is refused as a file, by its real path", cites=[f"{H}:141-142", f"{P}:130-132"],
         arguments={"action": "list", "path": "docs/here"}),
    # ---- read (house.ts 157-179) ----
    dict(name="an empty file says so", cites=[f"{H}:165", f"{P}:158-159"],
         setup=[{"write": "src/empty.txt", "text": ""}], arguments={"action": "read", "path": "src/empty.txt"}),
    dict(name="read limit 2000 exactly is allowed", cites=[f"{H}:159", f"{P}:148-149"],
         arguments={"action": "read", "path": "src/turn.cpp", "limit": 2000}),
    dict(name="read the last line alone has no footer", cites=[f"{H}:177", f"{P}:172-173"],
         arguments={"action": "read", "path": "src/turn.cpp", "offset": 6, "limit": 1}),
    dict(name="offset one past the last line is refused", cites=[f"{H}:166", f"{P}:161"],
         arguments={"action": "read", "path": "src/turn.cpp", "offset": 7}),
    dict(name="read through a link names the real file in a refusal", cites=[f"{H}:98,166", f"{P}:94,161"],
         arguments={"action": "read", "path": "docs/here", "offset": 9}),
    dict(name="read defaults to 400 lines", cites=[f"{H}:34,312", f"{P}:250"],
         setup=[{"write": "src/four-hundred-one.txt", "unit": "line\n", "count": 401}],
         arguments={"action": "read", "path": "src/four-hundred-one.txt"}),
    dict(name="read is not bounded by the grep size limit", cites=[f"{H}:157-178", f"{P}:147-173"],
         arguments={"action": "read", "path": "src/big.txt"}),
    dict(name="a CR before LF is dropped and a missing final newline still ends a line", cites=[f"{H}:106-111", f"{P}:101-108"],
         setup=[{"write": "src/crlf.txt", "text": "one\r\ntwo\r\nthree"}], arguments={"action": "read", "path": "src/crlf.txt"}),
    dict(name="bytes that are not UTF-8 read as U+FFFD", cites=[f"{H}:107", f"{P}:103"],
         setup=[{"write": "src/latin1.txt", "hex": "636166e90a"}], arguments={"action": "read", "path": "src/latin1.txt"}),
    dict(name="read stops before 1 MiB of output and says how to read on", cites=[f"{H}:36,168-177", f"{P}:162-173"],
         setup=[{"write": "src/long.txt", "unit": "y" * 1000 + "\n", "count": 1999}],
         arguments={"action": "read", "path": "src/long.txt", "limit": 2000}),
    dict(name="a single line over 1 MiB is refused", cites=[f"{H}:176", f"{P}:170-171"],
         setup=[{"write": "src/huge-line.txt", "unit": "x", "count": 1 << 20, "tail": "\n"}],
         arguments={"action": "read", "path": "src/huge-line.txt"}),
    dict(name="a NUL past the first 8192 bytes is not binary", cites=[f"{H}:45,101-103", f"{P}:41,97-98,155-156"],
         setup=[{"write": "src/late-nul.txt", "text": "first\n", "unit": "a", "count": 8192, "tail": "\u0000\n"}],
         arguments={"action": "read", "path": "src/late-nul.txt", "limit": 1}),
    # ---- grep (house.ts 213-273) ----
    dict(name="grep stops at 200 matches", cites=[f"{H}:37,259-268", f"{P}:214-221"],
         setup=[{"many": "many", "count": 250, "text": "hit\n"}], arguments={"action": "grep", "pattern": "hit", "path": "many"}),
    dict(name="grep cuts a line at 300 characters, not bytes", cites=[f"{H}:38,276-286", f"{P}:218"],
         setup=[{"write": "src/accent.txt", "text": "turn ", "unit": "é", "count": 400, "tail": "\n"}],
         arguments={"action": "grep", "pattern": "^turn", "path": "src/accent.txt"}),
    dict(name="a line of exactly 300 characters is not cut", cites=[f"{H}:276-286", f"{P}:218"],
         setup=[{"write": "src/three-hundred.txt", "unit": "q", "count": 300, "tail": "\n"}],
         arguments={"action": "grep", "pattern": "q", "path": "src/three-hundred.txt"}),
    dict(name="grep a binary file alone says no matches and one file skipped", cites=[f"{H}:236-240,270-271", f"{P}:211-213,223-226"],
         arguments={"action": "grep", "pattern": "x", "path": "bin/blob.bin"}),
    dict(name="grep a file over 4 MiB alone skips it", cites=[f"{H}:39,227-231", f"{P}:43,203-205"],
         arguments={"action": "grep", "pattern": "turn", "path": "src/big.txt"}),
    dict(name="grep never walks into a link, but a link named as the path is read by its real name", cites=[f"{H}:182-193", f"{P}:176-189"],
         arguments={"action": "grep", "pattern": "next", "path": "docs/here"}),
    dict(name="grep a directory skips the links in it", cites=[f"{H}:188-191", f"{P}:185-189"],
         arguments={"action": "grep", "pattern": "next", "path": "docs"}),
    dict(name="grep a path not in the source is refused", cites=[f"{H}:93-96", f"{P}:89-91"],
         arguments={"action": "grep", "pattern": "x", "path": "nope"}),
    dict(name="grep an absolute path is refused", cites=[f"{H}:87-88", f"{P}:84-85"],
         arguments={"action": "grep", "pattern": "x", "path": "/etc"}),
    dict(name="a path starting with a backslash is absolute", cites=[f"{H}:87-88", f"{P}:84-85"],
         arguments={"action": "list", "path": "\\etc"}),
    dict(name="a backslash .. segment is refused", cites=[f"{H}:89-90", f"{P}:86-87"],
         arguments={"action": "list", "path": "src\\..\\docs"}),
    dict(name="the pattern is checked before the path", cites=[f"{H}:214-226", f"{P}:194-199"],
         arguments={"action": "grep", "pattern": "turn(", "path": "/etc"}, error_starts=True),
    dict(name="a NUL late in a file does not make it binary for grep", cites=[f"{H}:101-103,236", f"{P}:97-98,211"],
         setup=[{"write": "src/late-nul.txt", "unit": "a", "count": 8192, "tail": "\u0000tail\n"}],
         arguments={"action": "grep", "pattern": "tail", "path": "src/late-nul.txt"}),
    dict(name="grep ignores case with (?i) at the start", cites=[f"{H}:213-226", f"{P}:192-197"],
         arguments={"action": "grep", "pattern": "(?i)^INT T[UV]RN", "path": "src/turn.cpp"}),
    dict(name="grep takes a character by its hexadecimal code", cites=[f"{H}:213-226", f"{P}:192-197"],
         arguments={"action": "grep", "pattern": "\\x74urn|\\u0074urn", "path": "src/turn.cpp"}),
    dict(name="grep looks ahead", cites=[f"{H}:213-226", f"{P}:192-197"],
         arguments={"action": "grep", "pattern": "turn(?= =)", "path": "src/turn.cpp"}),
    dict(name="grep looks behind", cites=[f"{H}:213-226", f"{P}:192-197"],
         arguments={"action": "grep", "pattern": "(?<=int )turn", "path": "src/turn.cpp"}),
    dict(name="grep matches a group again by its number", cites=[f"{H}:213-226", f"{P}:192-197"],
         arguments={"action": "grep", "pattern": "(\\+|=)=? 1;|(t)u\\2", "path": "src/turn.cpp"}),
    dict(name="grep repeats more than 1,000 times", cites=[f"{H}:213-226", f"{P}:192-197"],
         arguments={"action": "grep", "pattern": "x{0,1001}turn = 0", "path": "src/turn.cpp"}),
]

# The grep timeout is the Claude driver's alone (house.ts 40-44, 213-256; house.test.ts 260-273); the rpc driver has
# none, so this case is written by hand. The default is 2000 ms; the answer is the refusal, never a hang.
TIMEOUT_CASE = {
    "name": "catastrophic backtracking is stopped at the grep timeout",
    "from": "house.ts",
    "cites": [f"{H}:40-44,213-256,296", "drivers/claude/test/unit/house.test.ts:260-273"],
    "setup": [{"write": "src/redos.txt", "unit": "a", "count": 40, "tail": "!\n"}],
    "binding": DEFAULT_BINDING,
    "arguments": {"action": "grep", "pattern": "(a+)+$", "path": "src/redos.txt"},
    "error": "grep timed out after 2000 ms; narrow the pattern or the path.",
    "within_ms": 10000,
}

NOT_OFFERED_CASE = {
    "name": "with no source folder named, nexus_source is not offered",
    "from": "house.ts",
    "cites": [f"{H}:530-549", f"{H}:298", "drivers/claude/test/unit/house.test.ts:56-63"],
    "binding": {"source": "none"},
    "arguments": {"action": "about"},
    "offered": False,
    "error_any": True,
}


def shape(text):
    lines = text.split("\n")
    return {"lines": len(lines), "bytes": len(text.encode()), "head": lines[0], "tail": lines[-1]}


def main():
    # 1. v1 agrees with the shared corpus, word for word.
    for c in SHARED["cases"]:
        failed, text = v1({"binding": DEFAULT_BINDING, "arguments": c["arguments"]})
        if "want" in c:
            ok = not failed and text == c["want"]
        elif "error" in c:
            ok = failed and text == c["error"]
        else:
            ok = failed and text.startswith(c["error_starts"])
        if not ok:
            raise SystemExit(f"v1 disagrees with the shared corpus on {c['name']!r}: {text[:200]!r}")
    # 2. Each extra case, answered by v1.
    out = []
    for s in SPEC:
        case = {"name": s["name"], "from": "house_tool.py (same wording as house.ts)", "cites": s["cites"]}
        if s.get("setup"):
            case["setup"] = s["setup"]
        case["binding"] = s.get("binding", DEFAULT_BINDING)
        case["arguments"] = s["arguments"]
        if s.get("schema_excluded"):
            case["schema_excluded"] = True
        failed, text = v1(case)
        if s.get("error_starts"):
            assert failed, s["name"]
            case["error_starts"] = "The pattern is not a regular expression: "
            assert text.startswith(case["error_starts"]), text
        elif failed:
            case["error"] = text
        elif len(text.encode()) > EXACT_MAX:
            case["want_shape"] = shape(text)
        else:
            case["want"] = text
        out.append(case)
    out.append(TIMEOUT_CASE)
    out.append(NOT_OFFERED_CASE)
    doc = {
        "about": ("v1's nexus_source, as data (README.md). shared: the 27 cases of tests/driver/tool_cases.json "
                  "\"source\", which both v1 drivers answer word for word; cases: the rest of v1's behaviour, each "
                  "answered by v1 itself (generate.py). Each case builds the shared source folder, applies setup, "
                  "binds the source as binding says (root: the folder; link: a symbolic link to it; gone: a path "
                  "that is not there; none: no source named), calls nexus_source with arguments, and answers want "
                  "exactly, or want_shape, or is an error whose text is error exactly or starts with error_starts. "
                  "schema_excluded: tool.inputSchema refuses these arguments, so through MCP any error passes. "
                  "within_ms: the answer comes within that long. offered false: tools/list leaves nexus_source out."),
        "shared": {"corpus": "tests/driver/tool_cases.json", "key": "source", "schema_excluded": SHARED_SCHEMA_EXCLUDED},
        "tool": {"name": "nexus_source", "description": TOOLS["nexus_source"]["description"],
                 "inputSchema": TOOLS["nexus_source"]["inputSchema"], "cites": [f"{T}:996-1039"]},
        "default_grep_timeout_ms": 2000,
        "cases": out,
    }
    (HERE / "cases.json").write_text(json.dumps(doc, indent=1, ensure_ascii=False) + "\n")
    print(f"shared {len(SHARED['cases'])} ok; wrote {len(out)} cases")


if __name__ == "__main__":
    main()
