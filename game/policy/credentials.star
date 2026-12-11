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

def _upper_ai(ai):
    alpha = "abcdefghijklmnopqrstuvwxyz"
    ALPHA = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    digits = "0123456789"
    out = ""
    for i in range(len(ai)):
        ch = ai[i]
        idx = alpha.find(ch)
        if idx >= 0:
            out += ALPHA[idx]
        elif ALPHA.find(ch) >= 0 or digits.find(ch) >= 0:
            out += ch
        else:
            out += "_"
    return out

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
    target_domain = ask.get("target_domain", "").strip().lower()

    if not _valid_ai(ai) or not owner:
        return _fail_msg("invalid server caller ai or owner")
    if req_ai and req_ai != ai:
        return _fail_msg("cross-AI credential request ('" + req_ai + "' != '" + ai + "') is forbidden")

    domain = classify_domain(org)
    ai_tag = _upper_ai(ai)

    if op == "secrets.exec":
        if not is_admin or is_child:
            return _fail_msg("v2-secrets-exec-scope: nexus_secrets exec requires non-child admin seat; use brokered tools")
        return _ok_msg([], domain, secret = "*", service = "secrets.exec")

    if op == "secrets.set":
        if is_child:
            return _fail_msg("R241: child subagents cannot open interactive vault secret prompt")
        req_acct = ask.get("account", "").lower()
        if req_acct and req_acct != owner and not is_admin:
            return _fail_msg("R241: cross-owner vault account override ('" + req_acct + "' != '" + owner + "') is forbidden")
        acct = req_acct if req_acct else owner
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
        if allowed_map:
            if ai not in allowed_map:
                return _fail_msg("no " + op + " credential configured for AI '" + ai + "'")
            cfg_entry = allowed_map[ai]
            effective_sec = expected
            if type(cfg_entry) == "dict":
                cfg_sec = cfg_entry.get("secret", "")
                if cfg_sec and cfg_sec != expected:
                    return _fail_msg("service " + op + " secret '" + cfg_sec + "' must match per-AI secret " + expected)
                if cfg_sec:
                    effective_sec = cfg_sec
            elif type(cfg_entry) == "string" and cfg_entry and cfg_entry != expected:
                return _fail_msg("service " + op + " secret '" + cfg_entry + "' must match per-AI secret " + expected)
            for other_ai in allowed_map:
                if other_ai != ai:
                    other_entry = allowed_map[other_ai]
                    other_sec = ""
                    if type(other_entry) == "dict":
                        other_sec = other_entry.get("secret", "")
                    elif type(other_entry) == "string":
                        other_sec = other_entry
                    if other_sec and other_sec == effective_sec:
                        return _fail_msg("service " + op + " secret '" + other_sec + "' must be unique per AI")
        return _ok_msg([expected], domain, secret = expected, service = op)

    if op == "github":
        tl = target.strip().lower()
        mas_target = (
            target_domain == "mas-bandwidth" or
            tl == "mas-bandwidth" or
            tl.startswith("mas-bandwidth/") or
            tl.endswith("/mas-bandwidth") or
            tl.endswith(":mas-bandwidth") or
            "/mas-bandwidth/" in tl or
            ":mas-bandwidth/" in tl
        )
        if mas_target and (owner != "glenn" or domain != "mas-bandwidth"):
            return _fail_msg("repository '" + target + "' requires owner glenn in mas-bandwidth domain")
        return _ok_msg(["GH_CENTRAL_TOKEN"], domain, secret = "GH_CENTRAL_TOKEN", service = "github")

    return _fail_msg("unknown credential operation '" + op + "'")

def _empty_cairn_store_for_trace():
    return {"sessions": {}, "entries": {}, "log": []}

def test_credentials_policy():
    # Glenn + mas-bandwidth -> robot + _MAS keys
    r1 = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "op": "ssh", "target": "space", "target_domain": "mas-bandwidth"})
    if r1["outcome"] != "allowed" or r1["keys"] != ["ID_EMMA", "ID_EMMA_MAS"]:
        fail("expected glenn+mas to load ID_EMMA and ID_EMMA_MAS")

    # Unknown or mixed org falls back to robotgamedevelopers -> ONLY ID_EMMA, refuses _MAS!
    r2 = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth,robotgamedevelopers", "op": "ssh", "target": "vision"})
    if r2["keys"] != ["ID_EMMA"] or r2["domain"] != "robotgamedevelopers":
        fail("mixed workspace must drop to robotgamedevelopers")
    r3 = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "op": "ssh", "target": "space", "target_domain": "mas-bandwidth", "key_requested": "ID_EMMA_MAS"})
    if r3["outcome"] != "refused":
        fail("robot workspace must refuse _MAS key")

    # Non-owner (patrick) NEVER gets _MAS even in mas-bandwidth workspace!
    r4 = resolve_credentials({"ai": "muse", "owner": "patrick", "workspace_org": "mas-bandwidth", "op": "ssh", "target": "space", "key_requested": "ID_MUSE_MAS"})
    if r4["outcome"] != "refused":
        fail("non-owner patrick must never load _MAS key")
    r5 = resolve_credentials({"ai": "muse", "owner": "patrick", "workspace_org": "mas-bandwidth", "op": "ssh", "target": "bench"})
    if r5["keys"] != ["ID_MUSE"]:
        fail("patrick SSH must load ID_MUSE only")

    # secrets.exec admin-only non-child enforcement
    e1 = resolve_credentials({"ai": "emma", "owner": "glenn", "is_admin": False, "is_child": False, "op": "secrets.exec"})
    e2 = resolve_credentials({"ai": "emma", "owner": "glenn", "is_admin": True, "is_child": True, "op": "secrets.exec"})
    e3 = resolve_credentials({"ai": "emma", "owner": "glenn", "is_admin": True, "is_child": False, "op": "secrets.exec"})
    if e1["outcome"] != "refused" or e2["outcome"] != "refused" or e3["outcome"] != "allowed":
        fail("secrets.exec must allow non-child admin only")

    # Service keys + cross-AI refusal
    s1 = resolve_credentials({"ai": "emma", "owner": "glenn", "op": "bsky"})
    s2 = resolve_credentials({"ai": "muse", "owner": "patrick", "op": "mail", "requested_ai": "emma"})
    if s1["secret"] != "BSKY_EMMA" or s2["outcome"] != "refused":
        fail("service credential isolation failed")

    # R241 secrets.set live masked vault prompt binding & child/raw-secret refusal
    p_ok = resolve_credentials({"ai": "emma", "owner": "glenn", "account": "glenn", "is_child": False, "op": "secrets.set", "target": "OPENAI_API_KEY"})
    p_ch = resolve_credentials({"ai": "emma", "owner": "glenn", "is_child": True, "op": "secrets.set", "target": "OPENAI_API_KEY"})
    p_raw = resolve_credentials({"ai": "emma", "owner": "glenn", "is_child": False, "op": "secrets.set", "target": "OPENAI_API_KEY", "value": "sk-secret"})
    if p_ok["outcome"] != "allowed" or p_ok["vault_path"] != "vault/emma/glenn" or not p_ok["interactive_masked"]:
        fail("R241 secrets.set should bind live masked prompt to vault/emma/glenn")
    if p_ch["outcome"] != "refused" or p_raw["outcome"] != "refused":
        fail("R241 secrets.set must refuse child subagent and raw secret values")
    # Cross-owner secrets.set override refused for non-admin
    p_xown = resolve_credentials({"ai": "muse", "owner": "patrick", "account": "glenn", "is_admin": False, "is_child": False, "op": "secrets.set", "target": "OPENAI_API_KEY"})
    if p_xown["outcome"] != "refused":
        fail("R241 secrets.set must refuse cross-owner account override for non-admin")
    # Case-insensitive & URL GitHub mas-bandwidth refusal
    g_up = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "op": "github", "target": "MAS-BANDWIDTH/nexus"})
    g_url = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "op": "github", "target": "https://github.com/mas-bandwidth/nexus"})
    if g_up["outcome"] != "refused" or g_url["outcome"] != "refused":
        fail("case/URL mas-bandwidth GitHub target must be refused outside mas-bandwidth domain")
    # Duplicate per-AI service secret refused
    d_dup = resolve_credentials(
        {"ai": "emma", "owner": "glenn", "op": "discord"},
        {"discord_accounts": {"emma": {"secret": "DISCORD_EMMA"}, "rowan": {"secret": "DISCORD_EMMA"}}},
    )
    if d_dup["outcome"] != "refused":
        fail("duplicate per-AI Discord secret must be refused")
    d_dup_implicit = resolve_credentials(
        {"ai": "emma", "owner": "glenn", "op": "discord"},
        {"discord_accounts": {"emma": {}, "rowan": {"secret": "DISCORD_EMMA"}}},
    )
    if d_dup_implicit["outcome"] != "refused":
        fail("implicit duplicate per-AI Discord secret must be refused")
    # Case-insensitive target_domain and bare org target for mas-bandwidth refused
    g_td = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "op": "github", "target": "nexus", "target_domain": "MAS-BANDWIDTH"})
    g_org = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "op": "github", "target": "orgs/mas-bandwidth"})
    if g_td["outcome"] != "refused" or g_org["outcome"] != "refused":
        fail("uppercase target_domain or org-level mas-bandwidth target must be refused outside mas-bandwidth domain")
