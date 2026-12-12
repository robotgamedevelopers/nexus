"""Game Layer S2: per-AI, per-owner, and per-domain credential policy (docs/design/nexus-2-layers.md, §A7/S2)."""

REFUSED = "CREDENTIALS REFUSED"
KNOWN_ORGS = ["robotgamedevelopers", "mas-bandwidth"]

def _fail_msg(reason):
    return {"outcome": "refused", "reason": REFUSED + ": " + reason, "keys": []}

def _ok_msg(keys, domain, secret = "", service = ""):
    res = {"outcome": "allowed", "keys": keys, "domain": domain}
    if secret:
        res["secret"] = secret
    if service:
        res["service"] = service
    return res

# A seat's key tag, by the one seat-slug rule app/edges, app/broker, app/vault and app/users share
# (app/common/seat_key.h, audit r2 identity B). The seat slug is ^[a-z][a-z0-9_-]{0,30}$ and may not end in the mas
# suffix (_mas or -mas: it would name another seat's ID_<TAG>_MAS). Its tag is its upper case with '-' as '_'. Any
# other name gets no key name at all: the old fold sent every other character to '_' and kept upper case, so Emma and
# emma, or a.b and a_b, named the same key.
_SEAT_FIRST = "abcdefghijklmnopqrstuvwxyz"
_SEAT_REST = "abcdefghijklmnopqrstuvwxyz0123456789_-"

def _seat_refusal(seat):
    if type(seat) != "string" or len(seat) == 0 or len(seat) > 31 or _SEAT_FIRST.find(seat[0]) < 0:
        return "seat name is not a seat slug (^[a-z][a-z0-9_-]{0,30}$)"
    for i in range(len(seat)):
        if _SEAT_REST.find(seat[i]) < 0:
            return "seat name is not a seat slug (^[a-z][a-z0-9_-]{0,30}$)"
    if len(seat) >= 4 and (seat.endswith("_mas") or seat.endswith("-mas")):
        return "a seat slug may not end in the mas domain suffix (_mas or -mas)"
    return ""

def seat_key_tag(seat):
    """The seat's key tag (upper case, '-' as '_'), or "" when the seat may hold no key."""
    if _seat_refusal(seat):
        return ""
    return seat.upper().replace("-", "_")

def seat_key_refusal_among(seat, others):
    """Why seat may not hold keys beside the seats in others ("" when it may): the slug rule, or its tag is another
    seat's ('-' and '_' name the same key). A name equal to seat is the same seat, skipped."""
    why = _seat_refusal(seat)
    if why:
        return why
    mine = seat_key_tag(seat)
    for other in others:
        if other == seat:
            continue
        if seat_key_tag(other) == mine:
            return "its key tag ID_" + mine + " is the tag of seat '" + other + "' ('-' and '_' name the same key)"
    return ""

def _valid_ai(ai):
    if type(ai) != "string" or len(ai) == 0 or len(ai) > 64:
        return False
    allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-"
    for i in range(len(ai)):
        if allowed.find(ai[i]) < 0:
            return False
    return ai[0] != "." and ai[0] != "-"

def classify_domain(workspace_org):
    """Unknown or mixed workspace org always falls back to least-privilege robotgamedevelopers."""
    if workspace_org == "mas-bandwidth":
        return "mas-bandwidth"
    return "robotgamedevelopers"

def _service_secret(op, ai_tag):
    if op == "bsky":
        return "BSKY_" + ai_tag
    if op == "mail":
        return "MOX_" + ai_tag
    if op == "discord":
        return "DISCORD_" + ai_tag
    return ""

def resolve_credentials(ask, config = {}):
    """Pure credential resolution from server-bound caller metadata; never trusts caller override fields."""
    ai = ask.get("ai", "")
    owner = ask.get("owner", "").lower()
    org = ask.get("workspace_org", "")
    is_admin = bool(ask.get("is_admin", False))
    is_child = bool(ask.get("is_child", False))
    op = ask.get("op", "")
    target = ask.get("target", "")
    req_ai = ask.get("requested_ai", "")
    req_key = ask.get("key_requested", "")
    target_domain = ask.get("target_domain", "")

    if not _valid_ai(ai) or not owner:
        return _fail_msg("invalid server caller ai or owner")
    if req_ai and req_ai != ai:
        return _fail_msg("cross-AI credential request ('" + req_ai + "' != '" + ai + "') is forbidden")

    domain = classify_domain(org)
    # Key and service-secret names come from the seat slug only (seat_key rule). A seat that may hold no key, or
    # whose tag is another configured seat's, is refused every op that names a key.
    ai_tag = seat_key_tag(ai)
    if op in ["ssh", "bsky", "mail", "discord"]:
        # The roster is the server's (config "seats"): with none passed, or without this AI in it, no key is named,
        # since a tag clash could not be checked.
        seats = config.get("seats", None)
        if type(seats) != "list" or len(seats) == 0:
            return _fail_msg("no seat roster was passed, so no key is named for AI '" + ai + "'")
        if ai not in seats:
            return _fail_msg("AI '" + ai + "' is not in the seat roster")
        why = seat_key_refusal_among(ai, seats)
        if why:
            return _fail_msg("AI '" + ai + "' may hold no key: " + why)

    if op == "secrets.exec":
        if not is_admin or is_child:
            return _fail_msg("v2-secrets-exec-scope: nexus_secrets exec requires non-child admin seat; use brokered tools")
        return _ok_msg([], domain, secret = "*", service = "secrets.exec")

    if op == "secrets.set":
        if is_child:
            return _fail_msg("R241: child subagents cannot open interactive vault secret prompt")
        acct = ask.get("account", "").lower() if ask.get("account", "") else owner
        if not _valid_ai(acct):
            return _fail_msg("R241: invalid bound account '" + acct + "'")
        if not _valid_ai(target) or len(target) > 128:
            return _fail_msg("R241: invalid secret key name '" + target + "'")
        for bad_k in ["value", "secret", "secret_value", "plaintext", "password", "token"]:
            if bad_k in ask and ask[bad_k] != None and ask[bad_k] != "":
                return _fail_msg("R241: raw secret bytes must never pass through AI tool arguments")
        res = _ok_msg([], domain, service = "secrets.set")
        res["vault_path"] = "vault/" + ai + "/" + acct
        res["key_name"] = target
        res["interactive_masked"] = True
        res["allowed_outcomes"] = ["stored", "cancelled", "refused"]
        return res

    if op == "ssh":
        robot_key = "ID_" + ai_tag
        mas_key = "ID_" + ai_tag + "_MAS"
        mas_allowed = (owner == "glenn" and domain == "mas-bandwidth")
        if req_key and req_key != robot_key and (req_key != mas_key or not mas_allowed):
            return _fail_msg("requested SSH key '" + req_key + "' forbidden for owner=" + owner + " domain=" + domain)
        if target_domain == "mas-bandwidth" and not mas_allowed:
            return _fail_msg("mas-bandwidth host '" + target + "' requires owner glenn in mas-bandwidth domain")
        keys = [robot_key, mas_key] if mas_allowed else [robot_key]
        return _ok_msg(keys, domain, secret = keys[-1], service = "ssh")

    if op in ["bsky", "mail", "discord"]:
        expected = _service_secret(op, ai_tag)
        if req_key and req_key != expected:
            return _fail_msg("service " + op + " permits only " + expected + ", not " + req_key)
        allowed_map = config.get(op + "_accounts", {})
        if allowed_map and ai not in allowed_map:
            return _fail_msg("no " + op + " credential configured for AI '" + ai + "'")
        return _ok_msg([expected], domain, secret = expected, service = op)

    if op == "github":
        if target.startswith("mas-bandwidth/") and (owner != "glenn" or domain != "mas-bandwidth"):
            return _fail_msg("repository '" + target + "' requires owner glenn in mas-bandwidth domain")
        return _ok_msg(["GH_CENTRAL_TOKEN"], domain, secret = "GH_CENTRAL_TOKEN", service = "github")

    return _fail_msg("unknown credential operation '" + op + "'")

def _empty_cairn_store_for_trace():
    return {"sessions": {}, "entries": {}, "log": []}

_ROSTER = {"seats": ["emma", "muse", "patrick-ai"]}

def test_credentials_policy():
    # Glenn + mas-bandwidth -> robot + _MAS keys
    r1 = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "op": "ssh", "target": "space", "target_domain": "mas-bandwidth"}, _ROSTER)
    if r1["outcome"] != "allowed" or r1["keys"] != ["ID_EMMA", "ID_EMMA_MAS"]:
        fail("expected glenn+mas to load ID_EMMA and ID_EMMA_MAS")

    # Unknown or mixed org falls back to robotgamedevelopers -> ONLY ID_EMMA, refuses _MAS!
    r2 = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth,robotgamedevelopers", "op": "ssh", "target": "vision"}, _ROSTER)
    if r2["keys"] != ["ID_EMMA"] or r2["domain"] != "robotgamedevelopers":
        fail("mixed workspace must drop to robotgamedevelopers")
    r3 = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "op": "ssh", "target": "space", "target_domain": "mas-bandwidth", "key_requested": "ID_EMMA_MAS"}, _ROSTER)
    if r3["outcome"] != "refused":
        fail("robot workspace must refuse _MAS key")

    # Non-owner (patrick) NEVER gets _MAS even in mas-bandwidth workspace!
    r4 = resolve_credentials({"ai": "muse", "owner": "patrick", "workspace_org": "mas-bandwidth", "op": "ssh", "target": "space", "key_requested": "ID_MUSE_MAS"}, _ROSTER)
    if r4["outcome"] != "refused":
        fail("non-owner patrick must never load _MAS key")
    r5 = resolve_credentials({"ai": "muse", "owner": "patrick", "workspace_org": "mas-bandwidth", "op": "ssh", "target": "bench"}, _ROSTER)
    if r5["keys"] != ["ID_MUSE"]:
        fail("patrick SSH must load ID_MUSE only")

    # secrets.exec admin-only non-child enforcement
    e1 = resolve_credentials({"ai": "emma", "owner": "glenn", "is_admin": False, "is_child": False, "op": "secrets.exec"}, _ROSTER)
    e2 = resolve_credentials({"ai": "emma", "owner": "glenn", "is_admin": True, "is_child": True, "op": "secrets.exec"}, _ROSTER)
    e3 = resolve_credentials({"ai": "emma", "owner": "glenn", "is_admin": True, "is_child": False, "op": "secrets.exec"}, _ROSTER)
    if e1["outcome"] != "refused" or e2["outcome"] != "refused" or e3["outcome"] != "allowed":
        fail("secrets.exec must allow non-child admin only")

    # Service keys + cross-AI refusal
    s1 = resolve_credentials({"ai": "emma", "owner": "glenn", "op": "bsky"}, _ROSTER)
    s2 = resolve_credentials({"ai": "muse", "owner": "patrick", "op": "mail", "requested_ai": "emma"}, _ROSTER)
    if s1["secret"] != "BSKY_EMMA" or s2["outcome"] != "refused":
        fail("service credential isolation failed")

    # R241 secrets.set live masked vault prompt binding & child/raw-secret refusal
    p_ok = resolve_credentials({"ai": "emma", "owner": "glenn", "account": "glenn", "is_child": False, "op": "secrets.set", "target": "OPENAI_API_KEY"}, _ROSTER)
    p_ch = resolve_credentials({"ai": "emma", "owner": "glenn", "is_child": True, "op": "secrets.set", "target": "OPENAI_API_KEY"}, _ROSTER)
    p_raw = resolve_credentials({"ai": "emma", "owner": "glenn", "is_child": False, "op": "secrets.set", "target": "OPENAI_API_KEY", "value": "sk-secret"}, _ROSTER)
    if p_ok["outcome"] != "allowed" or p_ok["vault_path"] != "vault/emma/glenn" or not p_ok["interactive_masked"]:
        fail("R241 secrets.set should bind live masked prompt to vault/emma/glenn")
    if p_ch["outcome"] != "refused" or p_raw["outcome"] != "refused":
        fail("R241 secrets.set must refuse child subagent and raw secret values")

def _expect_eq(got, want, what):
    if got != want:
        fail(what + ": got " + repr(got) + ", want " + repr(want))

def _expect_true(cond, what):
    if not cond:
        fail(what)

def test_credentials_seat_key_rule():
    # The tag is the seat slug's upper case with '-' as '_' (app/common/seat_key.h).
    _expect_eq(seat_key_tag("patrick-ai"), "PATRICK_AI", "dash folds to underscore")
    _expect_eq(seat_key_tag("w2"), "W2", "digits kept")
    r = resolve_credentials({"ai": "patrick-ai", "owner": "patrick", "workspace_org": "robotgamedevelopers", "op": "ssh", "target": "vision"}, _ROSTER)
    _expect_eq(r["keys"], ["ID_PATRICK_AI"], "dash seat gets its key")
    # Names outside the slug rule get no key name: the old fold made Emma and emma, or a.b and a_b, one key.
    for bad in ["Emma", "a.b", "emma_mas", "emma-mas", "9lives", "x" * 32]:
        for op in ["ssh", "bsky", "mail", "discord"]:
            rb = resolve_credentials({"ai": bad, "owner": "glenn", "workspace_org": "mas-bandwidth", "op": op, "target": "space"}, {"seats": [bad, "emma"]})
            _expect_true("may hold no key" in rb["reason"], bad + " refused by the slug rule for " + op)
            _expect_eq(rb["outcome"], "refused", bad + " refused for " + op)
            _expect_eq(rb["keys"], [], bad + " gets no key for " + op)
    # A tag that is another configured seat's is refused (patrick-ai beside patrick_ai: ID_PATRICK_AI).
    seats = {"seats": ["patrick_ai", "patrick-ai", "emma"]}
    rc = resolve_credentials({"ai": "patrick-ai", "owner": "patrick", "workspace_org": "robotgamedevelopers", "op": "ssh", "target": "vision"}, seats)
    _expect_eq(rc["outcome"], "refused", "tag collision refused")
    _expect_true("patrick_ai" in rc["reason"], "names the clashing seat")
    rm = resolve_credentials({"ai": "patrick-ai", "owner": "patrick", "workspace_org": "robotgamedevelopers", "op": "mail"}, seats)
    _expect_eq(rm["outcome"], "refused", "service secret collision refused")
    # The seat itself in the roster is no collision.
    ro = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "op": "ssh", "target": "space"}, seats)
    _expect_eq(ro["keys"], ["ID_EMMA", "ID_EMMA_MAS"], "own name in roster is fine")
    _expect_eq(seat_key_refusal_among("patrick-ai", ["patrick-ai"]), "", "same seat skipped")

def test_credentials_need_a_roster():
    ask = {"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "op": "ssh", "target": "space"}
    for op in ["ssh", "bsky", "mail", "discord"]:
        a = dict(ask)
        a["op"] = op
        for cfg in [{}, {"seats": []}, {"seats": "emma"}]:
            r = resolve_credentials(a, cfg)
            _expect_eq(r["outcome"], "refused", op + " with no roster")
            _expect_eq(r["keys"], [], op + " names no key with no roster")
        r = resolve_credentials(a, {"seats": ["muse"]})
        _expect_eq(r["outcome"], "refused", op + " for an AI not in the roster")
    _expect_eq(resolve_credentials(ask)["outcome"], "refused", "no config at all")
    _expect_eq(resolve_credentials(ask, {"seats": ["emma"]})["keys"], ["ID_EMMA", "ID_EMMA_MAS"], "in the roster")
