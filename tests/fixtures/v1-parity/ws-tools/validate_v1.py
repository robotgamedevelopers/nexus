#!/usr/bin/env python3
"""Checks cases.json against v1 itself: v1's own helpers, built from main 01058c7a, run on the fixture's stubs.

    python3 -I validate_v1.py <dir holding v1's nexus-sprint, nexus-tools and nexus-nova> [cases.json]

Each helper case runs the built helper as v1's Claude driver runs it (drivers/claude/src/tool-helper.ts callHelperWith for
nexus-sprint and nexus-tools: the arguments as JSON on standard input, the result stdout on exit 0, else stderr trimmed;
drivers/claude/src/nova.ts callNova for nexus-nova: "Exit N\\n" and the output, timeoutSeconds kept from the helper), and
its text, isError and the stubs' call log are compared with the case. Cases the driver answers before any helper runs
(the service verbs, sprint.ts:24-25) and schema-level cases (the SDK refuses them against tools.json) are not run here.

The layout is v1's release tree: the helpers and the stubs in <root>/release/bin (nexus-tools runs nexus-sandbox beside
itself; nexus-nova finds nova-go-cache-clean beside itself first), the fleet controller stub at
<root>/release/drivers/fleet/python/bin/python3.13 (tools/toolkit/fleet.go: <dir of dir of exe>/drivers/fleet). No
network, no live service; it writes only under a temporary directory.
"""

import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
HELPERS = os.path.abspath(sys.argv[1])
CASES = sys.argv[2] if len(sys.argv) > 2 else os.path.join(HERE, "cases.json")
GO_CACHE_MARK = "This directory holds cached build artifacts from the Go build system.\n"

root = os.path.realpath(tempfile.mkdtemp(prefix="v1parity-ws-tools-"))
bin_dir = os.path.join(root, "release", "bin")
fleet_root = os.path.join(root, "release", "drivers", "fleet")
py_dir = os.path.join(fleet_root, "python", "bin")
work = os.path.join(root, "work")
places = {"{workdir}": os.path.join(work, "quill"), "{cache}": os.path.join(root, "gocache", "go-build"),
          "{notcache}": os.path.join(root, "notcache"), "{fleet_root}": fleet_root, "{bin}": bin_dir}
for d in [bin_dir, py_dir, os.path.join(work, "quill"), os.path.join(work, "marlow"), places["{cache}"],
          places["{notcache}"], os.path.join(root, "home")]:
    os.makedirs(d, exist_ok=True)
with open(os.path.join(places["{cache}"], "README"), "w") as f:
    f.write(GO_CACHE_MARK + "See golang.org to learn more about Go.\n")
for name in ["nova-sprint", "nova-go-cache-clean", "nexus-sandbox", "stub-log.sh"]:
    shutil.copy(os.path.join(HERE, "stubs", name), bin_dir)
for name in ["python3.13", "stub-log.sh"]:
    shutil.copy(os.path.join(HERE, "stubs", name), py_dir)
for name in ["nexus-sprint", "nexus-tools", "nexus-nova"]:
    shutil.copy(os.path.join(HELPERS, name), bin_dir)
services = os.path.join(root, "services.json")
with open(services, "w") as f:
    json.dump({"services": [{"name": "sprint", "argv": [os.path.join(bin_dir, "nova-sprint"), "run"], "env": {},
                             "cwd": root}]}, f)
os.chmod(services, 0o600)
LOGS = [os.path.join(bin_dir, "calls.log"), os.path.join(py_dir, "calls.log")]


def sub(v):
    if isinstance(v, str):
        for k, p in places.items():
            v = v.replace(k, p)
        return v
    if isinstance(v, list):
        return [sub(x) for x in v]
    if isinstance(v, dict):
        return {k: sub(x) for k, x in v.items()}
    return v


def calls():
    out = []
    for log in LOGS:
        if not os.path.exists(log):
            continue
        cur = None
        for line in open(log).read().split("\n"):
            parts = line.split("\t")
            if parts[0] == "call":
                cur = {"program": parts[1], "argv": parts[2:], "env": {}}
            elif parts[0] == "env" and cur is not None:
                k, _, v = parts[1].partition("=")
                cur["env"][k] = v
            elif parts[0] == "end" and cur is not None:
                out.append(cur)
                cur = None
    return out


SERVER_ENV = {"PATH": "/usr/bin:/bin", "HOME": os.path.join(root, "home"), "TZ": "America/New_York", "LANG": "C"}


def run_helper(c):
    """The result (isError, text) as v1's driver gives it."""
    tool, args = c["tool"], sub(c["args"])
    if tool == "nexus_tools":
        p = subprocess.run([os.path.join(bin_dir, "nexus-tools"), "mcp-call"], input=json.dumps(args).encode(),
                           capture_output=True, env=SERVER_ENV, timeout=60)
        return p.returncode != 0, p.stdout.decode() if p.returncode == 0 else p.stderr.decode().strip()
    if tool == "nexus_sprint":
        ctx = (["--admin"] if c["caller"] == "marlow" else []) + [c["caller"], services, os.path.join(work, c["caller"])]
        p = subprocess.run([os.path.join(bin_dir, "nexus-sprint"), "mcp-call"] + ctx, input=json.dumps(args).encode(),
                           capture_output=True, env=SERVER_ENV, timeout=60)
        return p.returncode != 0, p.stdout.decode() if p.returncode == 0 else p.stderr.decode().strip()
    # nexus_go_cache_clean: nova.ts callNova
    seconds = args.pop("timeoutSeconds", 10800)
    p = subprocess.Popen([os.path.join(bin_dir, "nexus-nova"), "mcp-call", "go-cache-clean"], stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=SERVER_ENV, start_new_session=True)
    try:
        out, _ = p.communicate(json.dumps(args).encode(), timeout=seconds)
        code = p.returncode
        said = ""
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        out, _ = p.communicate()
        code = "timeout"
        said = (f"Timed out after {seconds} s (the limit), killed: nexus-nova go-cache-clean was ended when its "
                "timeoutSeconds ran out. Run it again with a higher timeoutSeconds (any length; there is no upper limit).\n")
    return code != 0, f"Exit {code}\n{said}{out.decode()}"


cases = json.load(open(CASES))["cases"]
failed = checked = skipped = 0
for c in cases:
    e = c["expect"]
    if e.get("schema_level") or c["id"].startswith("sp-service-verb-"):
        skipped += 1
        continue
    for log in LOGS:
        if os.path.exists(log):
            os.remove(log)
    started = time.monotonic()
    is_error, text = run_helper(c)
    want = e.get("text")
    if "text_file" in e:
        want = open(os.path.join(HERE, e["text_file"]), "rb").read().decode()
    want = sub(want)
    problems = []
    if is_error != e["is_error"]:
        problems.append(f"isError {is_error}, want {e['is_error']}")
    if text != want:
        problems.append(f"text\n    got  {text!r}\n    want {want!r}")
    if "calls" in e:
        got = calls()
        wc = sub(e["calls"])
        if len(got) != len(wc):
            problems.append(f"{len(got)} calls, want {len(wc)}: {got!r}")
        for g, w in zip(got, wc):
            if g["program"] != w["program"] or g["argv"] != w["argv"]:
                problems.append(f"call {g['program']} {g['argv']!r}, want {w['program']} {w['argv']!r}")
            for k, v in w.get("env", {}).items():
                if g["env"].get(k) != v:
                    problems.append(f"{w['program']} env {k}={g['env'].get(k)!r}, want {v!r}")
    checked += 1
    if problems:
        failed += 1
        print(f"FAIL {c['id']}: " + "; ".join(problems))
    else:
        print(f"ok   {c['id']} ({time.monotonic() - started:.2f} s)")
shutil.rmtree(root)
print(f"validate_v1: {checked} cases run against v1, {skipped} not run (driver or schema level), {failed} failed")
sys.exit(1 if failed else 0)
