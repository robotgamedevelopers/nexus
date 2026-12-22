#!/usr/bin/env python3
"""Regenerates the nexus_roadmap v1-parity fixture by running v1's own helper (tools/roadmap at v1.0.80).

usage: python3 -I gen_v1_roadmap_fixture.py <fixture dir> <nexus-roadmap helper built from v1.0.80> <v1.0.80's tools.json>

Each case runs the helper exactly as the v1 drivers do (drivers/claude/src/tool-helper.ts callHelperWith,
drivers/rpc/nexus_rpc/tool_helper.py call): `<helper> mcp-call <project>`, the arguments as JSON on standard input,
an empty environment (no NEXUS_WALL_* set). The MCP result is the drivers' mapping: exit 0 is {isError: false, text:
stdout}; any other exit is {isError: true, text: stderr trimmed, or "Tool helper failed"}. A JSON body over 1 MiB is
refused by the driver before the helper runs. The project path in any text is written as {project}.
Writes cases.json (cases.in.json with each expect filled), expected/*.txt, expected/schema.json and inputs/derived/.
"""
import json, os, re, shutil, subprocess, sys, tempfile

LIMIT = 1024 * 1024
fixture, helper, tools_json = sys.argv[1], os.path.abspath(sys.argv[2]), sys.argv[3]


def resolve(v, expected):
    if isinstance(v, dict):
        if "$file" in v:
            return open(os.path.join(fixture, v["$file"]), encoding="utf-8").read()
        if "$repeat" in v:
            return v["$repeat"]["text"] * v["$repeat"]["count"]
        if "$expected_text_of" in v:
            return expected[v["$expected_text_of"]]
        return {k: resolve(x, expected) for k, x in v.items()}
    return v


def call(args, project):
    body = json.dumps(args, ensure_ascii=False, separators=(",", ":")).encode()
    if len(body) > LIMIT:
        return True, "Tool request exceeds 1 MiB"
    argv = [helper, "mcp-call"] + ([project] if project else [])
    p = subprocess.run(argv, input=body, env={}, capture_output=True, timeout=60)
    if p.returncode:
        return True, p.stderr.decode().strip() or "Tool helper failed"
    return False, p.stdout.decode()


def make_project(spec, expected):
    d = os.path.realpath(tempfile.mkdtemp(prefix="v1-roadmap-"))
    for path, content in (spec or {}).get("files", {}).items():
        full = os.path.join(d, path)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        open(full, "w", encoding="utf-8").write(resolve(content, expected))
    for path, target in (spec or {}).get("symlinks", {}).items():
        os.symlink(target, os.path.join(d, path))
    return d


def snapshot(d):
    out = {}
    for root, dirs, files in os.walk(d):
        for name in dirs + files:
            full = os.path.join(root, name)
            rel = os.path.relpath(full, d)
            if os.path.islink(full) or os.path.isdir(full):
                out[rel] = None
            else:
                out[rel] = open(full, encoding="utf-8", errors="replace").read()
    return out


spec = json.load(open(os.path.join(fixture, "cases.in.json"), encoding="utf-8"))
ex = os.path.join(fixture, "expected")
shutil.rmtree(ex, ignore_errors=True)
os.makedirs(ex)

# The served schema v1 lists for nexus_roadmap (tools/list).
tool = json.load(open(tools_json, encoding="utf-8"))["nexus_roadmap"]
json.dump({"name": "nexus_roadmap", "description": tool["description"], "inputSchema": tool["inputSchema"]},
          open(os.path.join(ex, "schema.json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)

# Derived inputs: the page render makes from page-prose.md (current), and the same with its first ✅ turned ❌ (drift).
data = open(os.path.join(fixture, "inputs/data.sexp"), encoding="utf-8").read()
prose = open(os.path.join(fixture, "inputs/page-prose.md"), encoding="utf-8").read()
err, current = call({"action": "render", "data": data, "page": prose}, None)
assert not err, current
drift = current.replace("✅", "❌", 1)
assert drift != current
os.makedirs(os.path.join(fixture, "inputs/derived"), exist_ok=True)
open(os.path.join(fixture, "inputs/derived/page-current.md"), "w", encoding="utf-8").write(current)
open(os.path.join(fixture, "inputs/derived/page-drift.md"), "w", encoding="utf-8").write(drift)

texts = {}
for case in spec["cases"]:
    name = case["name"]
    if case.get("expect", {}).get("refused_by_schema"):
        continue
    project = None if case.get("no_project") else make_project(case.get("project"), texts)
    before = snapshot(project) if project else {}
    is_error, text = call(resolve(case["args"], texts), project)
    if project:
        text = text.replace(project, "{project}")
    texts[name] = text
    if name == "version":
        assert re.fullmatch(r"nova-roadmap \S+\n", text), text
        case["expect"] = {"isError": is_error, "text": {"$regex": r"^nova-roadmap \S+\n$"}}
        case["note"] = case.get("note", "") + f" This build said {text.strip()!r}."
    elif "\n" in text or len(text) > 160:
        open(os.path.join(ex, name + ".txt"), "w", encoding="utf-8").write(text)
        case["expect"] = {"isError": is_error, "text": {"$file": "expected/" + name + ".txt"}}
    else:
        case["expect"] = {"isError": is_error, "text": text}
    if project:
        after = snapshot(project)
        changed = sorted(k for k in set(before) | set(after) if before.get(k, 0) != after.get(k, 0))
        want = case.get("expect_files", {})
        for path, content in want.items():
            assert after.get(path) == resolve(content, texts), (name, path)
        for path in case.get("expect_absent", []):
            assert path not in after, (name, path)
        for path in changed:  # what the call wrote that the case did not name: recorded as v1 wrote it
            if path in want:
                continue
            assert after.get(path) is not None, (name, path, "not a file")
            rel = "expected/" + name + ".files/" + path
            os.makedirs(os.path.dirname(os.path.join(fixture, rel)), exist_ok=True)
            open(os.path.join(fixture, rel), "w", encoding="utf-8").write(after[path])
            case.setdefault("expect_files", {})[path] = {"$file": rel}
        shutil.rmtree(project)
    print(f"{name}\t{'ERR' if is_error else 'OK'}\t{text[:90]!r}")

json.dump(spec, open(os.path.join(fixture, "cases.json"), "w", encoding="utf-8"), indent=1, ensure_ascii=False)
print(len(spec["cases"]), "cases")
