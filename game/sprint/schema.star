"""Game Layer S7 schema, record constructors, and strict contract validators."""

KEY_META = "sprint/meta"
KEY_STREAM = "sprint/stream/"
KEY_CARD = "sprint/card/"
KEY_CONSUMER = "sprint/consumer/"
KEY_ROW = "sprint/row/"
KEY_JUDGE = "sprint/judge/"

CARD_STATES = [
    "waiting", "queued", "working", "reading", "judging",
    "ready_to_land", "landing", "landed", "held", "failed", "dropped",
]
ACTIVE_CARD_STATES = [
    "waiting", "queued", "working", "reading", "judging", "ready_to_land", "landing",
]
TERMINAL_CARD_STATES = ["landed", "failed", "dropped"]
CONSUMER_STATES = ["dealt", "taken", "done", "returned", "expired"]
ROLES = ["worker", "reader", "coordinator", "none"]

_HEX_CHARS = "0123456789abcdef"
_SLUG_FIRST = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
_SLUG_REST = _SLUG_FIRST + "._-"

def is_full_sha(s):
    if type(s) != "string" or len(s) != 40:
        return False
    for i in range(40):
        if s[i] not in _HEX_CHARS:
            return False
    return True

def validate_slug(s):
    if type(s) != "string" or len(s) == 0 or len(s) > 64:
        return False
    if s[0] not in _SLUG_FIRST:
        return False
    for i in range(len(s)):
        if s[i] not in _SLUG_REST:
            return False
    return True

def validate_commit_identity(name, email):
    if type(name) != "string" or type(email) != "string":
        return {"ok": False, "why": "identity name and email must be strings"}
    n = name.strip()
    e = email.strip()
    if not n or not e:
        return {"ok": False, "why": "commit identity name and email must be non-empty"}
    bad_chars = ["\"", "'", "\\", "$", "`", "<", ">", "\n", "\r"]
    for ch in bad_chars:
        if ch in n or ch in e:
            return {"ok": False, "why": "forbidden character in commit identity: " + ch}
    if " " in e or e.count("@") != 1:
        return {"ok": False, "why": "commit email must be a single email address"}
    parts = e.split("@")
    if not parts[0] or "." not in parts[1]:
        return {"ok": False, "why": "commit email missing domain"}
    return {"ok": True, "name": n, "email": e}

def _clean_rel_path(p):
    if type(p) != "string":
        return ""
    for ch in p.elems():
        if ch < " " or ch == "\x7f":
            return ""
    s = p.strip()
    if not s or "\\" in s or s.startswith("/"):
        return ""
    parts = []
    for seg in s.split("/"):
        if seg == "" or seg == ".":
            continue
        if seg == "..":
            return ""
        parts.append(seg)
    return "/".join(parts)

def _has_dotdot(p):
    if p == ".." or "\\" in p:
        return True
    for seg in p.split("/"):
        if seg == "..":
            return True
    return False

def path_in_scope(changed_path, allowed_paths):
    c = _clean_rel_path(changed_path)
    if not c or _has_dotdot(c):
        return False
    for raw in allowed_paths:
        a = _clean_rel_path(raw)
        if not a or _has_dotdot(a):
            continue
        if c == a or c.startswith(a + "/"):
            return True
    return False

def all_paths_in_scope(touched_paths, allowed_paths):
    outside = []
    for p in touched_paths:
        if not path_in_scope(p, allowed_paths):
            outside.append(p)
    return {"ok": len(outside) == 0, "outside": outside}

def extract_report_fields(report_text):
    verdict = ""
    head = ""
    one_thing = ""
    proposed = []
    if type(report_text) != "string":
        return {"verdict": "", "head": "", "the_one_thing_left": "", "paths_proposed": []}
    for raw in report_text.splitlines():
        line = raw.strip()
        low = line.lower()
        if low.startswith("verdict:"):
            val = line.split(":", 1)[1].strip().upper()
            if val:
                verdict = val.split()[0]
        elif low.startswith("head:"):
            val = line.split(":", 1)[1].strip()
            if val:
                head = val.split()[0].lower()
        elif low.startswith("the one thing left:"):
            one_thing = line.split(":", 1)[1].strip()
        elif low.startswith("paths-proposed:"):
            rest = line.split(":", 1)[1].strip()
            for tok in rest.replace(",", " ").split():
                t = tok.strip()
                if t and t != "none":
                    proposed.append(t)
    return {
        "verdict": verdict,
        "head": head,
        "the_one_thing_left": one_thing,
        "paths_proposed": proposed,
    }

def new_meta(epoch = 1):
    return {
        "epoch": epoch,
        "identity": {"name": "", "email": ""},
        "trace_enabled": False,
        "coordinator": "",
        "active_policy": "default",
    }

def new_stream(name, repo, base = "main", base_sha = "", mode = "auto", forge = "github", land = "main", gates = []):
    return {
        "name": name,
        "repo": repo,
        "base": base,
        "base_sha": base_sha,
        "mode": mode,
        "forge": forge,
        "land": land,
        "gates": list(gates),
        "parked": False,
        "held": False,
        "done_emitted": False,
        "done_outcome": "",
    }

def new_card(card_id, stream, paths, done_when, needs = [], tier = "pro", priority = 50, kind = "producer", base_sha = "", reviews_required = 1):
    init_state = "waiting" if len(needs) > 0 else "queued"
    return {
        "id": card_id,
        "stream": stream,
        "kind": kind,
        "state": init_state,
        "attempt": 1,
        "base_sha": base_sha,
        "branch": "sprint/" + stream + "/" + card_id,
        "head_sha": "",
        "merge_sha": "",
        "paths": list(paths),
        "done_when": list(done_when),
        "tier": tier,
        "needs": list(needs),
        "owner_seat": "",
        "author_seats": [],
        "reworks": 0,
        "the_one_thing_left": "",
        "paths_proposed": [],
        "hold_reason": "",
        "priority": priority,
        "read_ok": False,
        "read_ok_count": 0,
        "reviews_required": reviews_required,
        "gate_ok": False,
        "paths_ok": False,
        "ci_ok": False,
        "gen": 0,
    }

def new_consumer(cid, card_id, kind, attempt, gen, seat, dealt_at_ms, lease_ms, review_slot = 0):
    return {
        "id": cid,
        "card_id": card_id,
        "kind": kind,
        "attempt": attempt,
        "review_slot": review_slot,
        "gen": gen,
        "state": "dealt",
        "seat": seat,
        "head_sha": "",
        "verdict": "",
        "finding": "",
        "dealt_at_ms": dealt_at_ms,
        "lease_until_ms": dealt_at_ms + lease_ms,
        "heartbeat_ms": dealt_at_ms,
        "usage": "",
        "cost_usd": 0.0,
    }

def new_row(name, role = "none", kind = "ai", tiers = ["pro"], session = "", held = False):
    return {
        "name": name,
        "role": role,
        "kind": kind,
        "tiers": list(tiers),
        "session": session,
        "held": held,
        "hold_reason": "",
        "hand": [],
        "online": True,
        "retired": False,
        "last_seen_ms": 0,
    }

def new_judgement(jid, card_id, stream, kind, choices, reason, created_at_ms):
    return {
        "id": jid,
        "card_id": card_id,
        "stream": stream,
        "kind": kind,
        "state": "open",
        "choices": list(choices),
        "chosen": "",
        "reason": reason,
        "closed_by": "",
        "created_at_ms": created_at_ms,
        "retries": 0,
    }

def test_schema_sha_and_paths():
    good_sha = "0123456789abcdef0123456789abcdef01234567"
    assert_true(is_full_sha(good_sha), "40-hex lowercase valid")
    assert_true(not is_full_sha("012345"), "short sha invalid")
    assert_true(not is_full_sha("0123456789ABCDEF0123456789abcdef01234567"), "uppercase sha invalid")
    assert_true(not is_full_sha("z123456789abcdef0123456789abcdef01234567"), "non-hex invalid")

    res_ok = all_paths_in_scope(["game/sprint/schema.star", "tests/a.cpp"], ["game/sprint", "tests/a.cpp"])
    assert_true(res_ok["ok"], "in-scope paths accepted")
    res_bad = all_paths_in_scope(["game/sprint/schema.star", "../secret"], ["game/sprint"])
    assert_true(not res_bad["ok"] and len(res_bad["outside"]) == 1, "outside or dotdot rejected")
    res_pfx = all_paths_in_scope(["game/sprint_other/x.star"], ["game/sprint"])
    assert_true(not res_pfx["ok"], "sibling prefix without slash must not match")

def test_schema_identity_and_report():
    assert_true(validate_commit_identity("Emma Antigravity", "emma@example.com")["ok"], "valid identity")
    assert_true(not validate_commit_identity("Bad`Name", "emma@example.com")["ok"], "backtick refused")
    assert_true(not validate_commit_identity("Emma", "not-an-email")["ok"], "bad email refused")
    rep = "Verdict: LAND\nHead: 0123456789abcdef0123456789abcdef01234567\nTHE ONE THING LEFT: fix lease\nPATHS-PROPOSED: game/sprint/run.star, docs/x.md"
    parsed = extract_report_fields(rep)
    assert_eq(parsed["verdict"], "LAND", "verdict extracted")
    assert_eq(parsed["head"], "0123456789abcdef0123456789abcdef01234567", "head extracted")
    assert_eq(parsed["the_one_thing_left"], "fix lease", "one thing left extracted")
    assert_eq(parsed["paths_proposed"], ["game/sprint/run.star", "docs/x.md"], "paths proposed extracted")

def test_schema_path_in_scope_rejects_traversal_and_absolute():
    allowed = ["game/sprint/a.star", "core/window"]
    assert_true(path_in_scope("game/sprint/a.star", allowed), "exact match")
    assert_true(path_in_scope("././game/sprint/a.star", allowed), "leading ./ normalized")
    assert_true(path_in_scope("core/window/linux.cpp", allowed), "subdir in scope")
    assert_true(not path_in_scope("/game/sprint/a.star", allowed), "absolute path rejected")
    assert_true(not path_in_scope("core/window/../crypto/aes.cpp", allowed), "dotdot traversal rejected")
    assert_true(not path_in_scope("core/window\\..\\crypto\\aes.cpp", allowed), "backslash traversal rejected")
    assert_true(not path_in_scope("core/window\x00/a.cpp", allowed), "NUL byte rejected")
    assert_true(not path_in_scope("game/sprint/a.star\n", allowed), "control char rejected")
    assert_true(not path_in_scope("core/window/\x1b[31m.cpp", allowed), "ANSI escape rejected")
