#!/usr/bin/env python3
"""v1-parity acceptance test for nexus_cairn on v2's MCP surface.

Drives v2's broker host (app/broker/broker_main.cpp: `nexus_broker_host --stdio`, newline-delimited JSON-RPC) with
the calls in tests/fixtures/v1-parity/cairn/cases.json and compares each answer with what v1 (main 01058c7a5, the
nexus-cairn helper behind nexus_cairn) gave for the same call, from expected.json.

    python3 -I tests/behaviour/v1-parity/cairn/test_cairn_v1_parity.py --broker <build>/app/nexus_broker_host \
        [--nova-bin-dir DIR] [--own-only] [--require-own]

What is compared, per call (cases.json "layer"):
  helper  isError and the text, byte for byte after the fixture's "normalise" masks (a timing, a stamp).
  schema  only that v2 refuses the call: v1's inputSchema refused it before the helper ran. A JSON-RPC error or a
          result with isError true both count.
Scenarios of mode "own" (ais.json "cairns": the AI's own store, nexus's old store as <previous>) are given to the broker
host as --cairns and --server-dir, whose cairn/<session> is <previous>. They need the packaged helper, nexus-cairn, in
--nova-bin-dir; without it they are listed as NOT DRIVEN, and --require-own makes that a failure. --own-only drives these
alone (the test app_broker_cairn_kept_notes_test of app/tests, whose helper is built from tools/cairn). Each scenario gets a fresh HOME and TMPDIR and its own session ID, so it starts from empty stores.

Exit: 0 every driven call matched; 1 a call did not match (each named, with v1's and v2's answers); 2 could not run
(no broker binary, the broker refused to start or to initialise).
"""
import argparse
import hashlib
import hmac
import json
import os
import re
import secrets
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FIXTURE = os.path.normpath(os.path.join(HERE, "..", "..", "..", "fixtures", "v1-parity", "cairn"))
AI, OWNER, ORG = "quill", "tester", ""  # synthetic caller


def expand(v):
    if isinstance(v, dict):
        if set(v) == {"$repeat"}:
            s, n = v["$repeat"]
            return s * n
        return {k: expand(x) for k, x in v.items()}
    if isinstance(v, list):
        return [expand(x) for x in v]
    return v


def claim(session):
    # app/broker/policy.cpp canonical_caller_claim: account empty, so the bound account is the owner.
    lp = lambda s: f"{len(s.encode())}:{s}"
    return f"v2-broker-auth|{lp(AI)}|{lp(OWNER)}|{lp(ORG)}|{lp(OWNER)}|{lp(session)}|adm=0|chd=0"


class Broker:
    def __init__(self, binary, session, home, nova_bin_dir, extra=()):
        key = secrets.token_hex(32)
        token = hmac.new(key.encode(), claim(session).encode(), hashlib.sha256).hexdigest()
        argv = [binary, "--ai", AI, "--owner", OWNER, "--session", session, "--stdio", *extra]
        if nova_bin_dir:
            argv[1:1] = ["--nova-bin-dir", nova_bin_dir]
        env = {"PATH": "/usr/bin:/bin", "HOME": home, "TMPDIR": home, "LANG": "C.UTF-8",
               "NEXUS_BROKER_HMAC_KEY": key, "NEXUS_BROKER_AUTH_TOKEN": token}
        self.p = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
        self.next_id = 1

    def rpc(self, method, params=None):
        msg = {"jsonrpc": "2.0", "id": self.next_id, "method": method}
        self.next_id += 1
        if params is not None:
            msg["params"] = params
        self.p.stdin.write((json.dumps(msg, ensure_ascii=False) + "\n").encode())
        self.p.stdin.flush()
        line = self.p.stdout.readline()
        if not line:
            err = self.p.stderr.read().decode(errors="replace").strip()
            raise RuntimeError(f"broker closed its output (exit {self.p.wait()}): {err}")
        return json.loads(line)

    def close(self):
        try:
            self.p.stdin.close()
            self.p.wait(timeout=10)
        except Exception:
            self.p.kill()


def answer(reply):
    """(refused_by_protocol, isError, text) of one tools/call reply."""
    if "error" in reply:
        return True, True, reply["error"].get("message", "")
    res = reply.get("result", {})
    text = "".join(c.get("text", "") for c in res.get("content", []) if c.get("type") == "text")
    return False, bool(res.get("isError")), text


def masked(text, rules):
    for pat, rep in rules:
        text = re.sub(pat, rep, text)
    return text


# nexus_cairn is not v1's helper: the stub and the unknown entry key are the failures (row 1.5).
# Every driven scenario/call is a case of its own; the ones failing today are pinned below.
EXPECTED_FAIL = frozenset({
    "session-notes/index-empty", "session-notes/search-empty-store", "session-notes/open",
    "session-notes/index-after-open", "session-notes/append-new", "session-notes/append-same-again",
    "session-notes/append-other-text", "session-notes/receipt-exact", "session-notes/receipt-unknown",
    "session-notes/append-second", "session-notes/append-whitespace-unicode",
    "session-notes/receipt-whitespace-unicode", "session-notes/index-all", "session-notes/index-limit-2",
    "session-notes/search-hit", "session-notes/search-limit-1", "session-notes/search-miss",
    "session-notes/import-session-store", "session-notes/append-max-text", "session-notes/append-no-entry",
    "session-notes/append-dotdot-entry", "session-notes/append-space-entry", "session-notes/append-slash-entry",
    "session-notes/append-trailing-dot-entry", "session-notes/append-device-entry",
    "session-notes/append-long-entry", "session-notes/append-128-entry", "session-notes/receipt-no-entry",
    "session-notes/search-blank-query", "session-notes/index-final",
    "inspection/version", "inspection/stats-files", "inspection/document-search-files",
    "inspection/document-search-no-query", "inspection/check-files", "inspection/verify-files",
    "inspection/verify-broken-link", "inspection/verify-broken-link-info", "inspection/self-talk",
    "inspection/stats-dotdot-name", "inspection/stats-absolute-name", "inspection/stats-not-markdown",
    "inspection/stats-257-files", "inspection/append-then-stats-store", "inspection/stats-own-notes",
    "inspection/document-search-own-notes",
})
def drive_own(sc, a, want, rules_all, passed, failed, order, results):
    """One scenario of the AI's own store. Its calls on <previous> are v1's: that store was written before v2."""
    helper = os.path.join(os.path.abspath(a.nova_bin_dir), "nexus-cairn")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = os.path.realpath(tmp)
        home, server, own = (os.path.join(tmp, d) for d in ("home", "server", "own/cairns"))
        for d in (home, server, os.path.dirname(own)):
            os.makedirs(d, 0o700)
        session = str(sc["session_id"])
        previous = os.path.join(server, "cairn", session)
        b = Broker(os.path.abspath(a.broker), session, home, os.path.abspath(a.nova_bin_dir),
                   ("--cairns", own, "--server-dir", server))
        try:
            if "result" not in b.rpc("initialize", {"protocolVersion": "2024-11-05", "capabilities": {},
                                                    "clientInfo": {"name": "v1-parity", "version": "0"}}):
                raise RuntimeError("initialize refused")
            for c in sc["calls"]:
                exp = want[(sc["name"], c["name"])]
                args = expand(c["args"])
                if c.get("store") == "previous":
                    os.makedirs(os.path.dirname(previous), 0o700, exist_ok=True)
                    p = subprocess.run([helper, "mcp-call", previous], input=json.dumps(args).encode(),
                                       env={"TMPDIR": tmp}, capture_output=True, timeout=60)
                    by_protocol, is_err = False, bool(p.returncode)
                    text = p.stderr.decode().strip() if is_err else p.stdout.decode()
                else:
                    by_protocol, is_err, text = answer(b.rpc("tools/call", {"name": "nexus_cairn", "arguments": args}))
                for path, name in ((own, "<store>"), (previous, "<previous>"), (tmp, "<tmp>")):
                    text = text.replace(path, name)
                rules = rules_all + c.get("normalise", [])
                ident = f"{sc['name']}/{c['name']}"
                order.append(ident)
                if not by_protocol and is_err == exp["isError"] and masked(text, rules) == masked(exp["text"], rules):
                    results[ident] = True
                    passed += 1
                else:
                    results[ident] = False
                    failed.append(f"{sc['name']}/{c['name']} ({c['cite']})\n    v1: isError={exp['isError']} "
                                  f"{exp['text'][:600]!r}\n    v2: isError={is_err} {text[:600]!r}")
        finally:
            b.close()
    return passed


def parity_line(suite, passed, failed):
    # The lines tests/behaviour/v1-parity/common/v1_check.h prints, which inverse_step.py reads: V1-CARD, then PARITY.
    print("V1-CARD %s checks=%d failed=%d cases=%d listed=%d list=yes"
          % (suite, passed + failed, failed, passed + failed, len(EXPECTED_FAIL)))
    line = "PARITY %s passed=%d failed=%d" % (suite, passed, failed)
    print(line)
    import os
    d = os.environ.get("NEXUS_PARITY_DIR")
    if d:
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, suite), "w", encoding="utf-8") as fh:
            fh.write(line + "\n")

def could_not_run(why):
    # common/v1_check.h's SETUP: a broken rig is exit 2 and one line, never counted, with no PARITY line.
    print(f"V1-SETUP-FAILED v1_parity_cairn COULD NOT RUN: {why}")
    return 2


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--broker", default=os.environ.get("NEXUS_BROKER_HOST", ""))
    ap.add_argument("--nova-bin-dir", default=os.environ.get("NEXUS_NOVA_BIN_DIR", ""))
    ap.add_argument("--require-own", action="store_true")
    ap.add_argument("--own-only", action="store_true")
    a = ap.parse_args()
    if not a.broker or not os.access(a.broker, os.X_OK):
        return could_not_run(f"no broker host binary (--broker or NEXUS_BROKER_HOST): {a.broker!r}")
    cases = json.load(open(os.path.join(FIXTURE, "cases.json"), encoding="utf-8"))
    expected = json.load(open(os.path.join(FIXTURE, "expected.json"), encoding="utf-8"))
    want = {(s["name"], r["name"]): r for s in expected["scenarios"] for r in s["results"]}
    passed, failed, undriven = 0, [], 0
    order, results = [], {}
    for sc in cases["scenarios"]:
        if sc["mode"] == "own":
            if not a.nova_bin_dir or not os.access(os.path.join(a.nova_bin_dir, "nexus-cairn"), os.X_OK):
                undriven += len(sc["calls"])
                print(f"NOT DRIVEN {sc['name']}: {len(sc['calls'])} calls need the packaged nexus-cairn (app_broker_cairn_kept_notes_test)")
                continue
            try:
                passed = drive_own(sc, a, want, cases.get("normalise", []), passed, failed, order, results)
            except RuntimeError as e:
                return could_not_run(f"{sc['name']}: {e}")
            continue
        if a.own_only:
            continue
        with tempfile.TemporaryDirectory() as home:
            session = f"{sc['session_id']}{os.getpid() % 100000:05d}"
            b = Broker(os.path.abspath(a.broker), session, home, a.nova_bin_dir)
            try:
                init = b.rpc("initialize", {"protocolVersion": "2024-11-05", "capabilities": {},
                                            "clientInfo": {"name": "v1-parity", "version": "0"}})
                if "result" not in init:
                    return could_not_run(f"initialize refused: {init}")
                listed = b.rpc("tools/list", {})
                tools = {t["name"]: t for t in listed.get("result", {}).get("tools", [])}
                if "nexus_cairn" in tools:
                    passed += 1
                    order.append(f"{sc['name']}/tools-list")
                    results[f"{sc['name']}/tools-list"] = True
                else:
                    failed.append(f"{sc['name']}/tools-list: tools/list has no nexus_cairn")
                    order.append(f"{sc['name']}/tools-list")
                    results[f"{sc['name']}/tools-list"] = False
                for c in sc["calls"]:
                    exp = want[(sc["name"], c["name"])]
                    reply = b.rpc("tools/call", {"name": "nexus_cairn", "arguments": expand(c["args"])})
                    by_protocol, is_err, text = answer(reply)
                    rules = cases.get("normalise", []) + c.get("normalise", [])
                    if c["layer"] == "schema":
                        ok = is_err
                    else:
                        ok = (not by_protocol and is_err == exp["isError"]
                              and masked(text, rules) == masked(exp["text"], rules))
                    order.append(f"{sc['name']}/{c['name']}")
                    results[f"{sc['name']}/{c['name']}"] = ok
                    if ok:
                        passed += 1
                    else:
                        failed.append(f"{sc['name']}/{c['name']} ({c['cite']})\n"
                                      f"    v1: isError={exp['isError']} {masked(exp['text'], rules)[:600]!r}\n"
                                      f"    v2: isError={is_err}{' (JSON-RPC error)' if by_protocol else ''} "
                                      f"{masked(text, rules)[:600]!r}")
            except RuntimeError as e:
                return could_not_run(f"{sc['name']}: {e}")
            finally:
                b.close()
    for f in failed:
        print("FAIL " + f)
    problems = 0
    for name in order:
        if results[name]:
            print("CASE v1_parity_cairn %s pass" % name)
            if name in EXPECTED_FAIL:
                print("V1-LIST-PASSES v1_parity_cairn %s" % name)
                problems += 1
        else:
            print("CASE v1_parity_cairn %s fail failed=1 checks=1%s"
                  % (name, " listed" if name in EXPECTED_FAIL else ""))
            if name not in EXPECTED_FAIL:
                print("V1-UNLISTED v1_parity_cairn %s" % name)
                problems += 1
    for name in EXPECTED_FAIL:
        if name not in results:
            print("V1-LIST-UNMATCHED v1_parity_cairn %s" % name)
            problems += 1
    print(f"nexus_cairn v1 parity: {passed} passed, {len(failed)} failed, {undriven} not driven")
    parity_line("app_broker_cairn_kept_notes" if a.own_only else "v1_parity_cairn", passed, len(failed))
    if failed or problems or (a.require_own and undriven):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
