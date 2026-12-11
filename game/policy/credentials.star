"""Game Layer S2: per-AI, per-owner, and per-domain credential policy (docs/design/nexus-2-layers.md, §A7/S2)."""

REFUSED = "CREDENTIALS REFUSED"
KNOWN_ORGS = ["robotgamedevelopers", "mas-bandwidth"]

_BAD_CTRL = "\u0000\u0001\u0002\u0003\u0004\u0005\u0006\u0007\u0008\u0009\u000a\u000b\u000c\u000d\u000e\u000f\u0010\u0011\u0012\u0013\u0014\u0015\u0016\u0017\u0018\u0019\u001a\u001b\u001c\u001d\u001e\u001f\u007f"
_RAW_SECRET_KEYS = [
    "value",
    "values",
    "secret",
    "secrets",
    "secret_value",
    "plaintext",
    "password",
    "passphrase",
    "token",
    "api_key",
    "private_key",
    "credential",
    "credentials",
]

def _has_ctrl(s):
    for i in range(len(_BAD_CTRL)):
        if _BAD_CTRL[i] in s:
            return True
    return False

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
    if ".." in ai:
        return False
    allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-"
    for i in range(len(ai)):
        if allowed.find(ai[i]) < 0:
            return False
    return ai[0] != "." and ai[0] != "-"

def _normalize_repo_slug(raw):
    if type(raw) != "string":
        return ""
    s = raw.strip().lower()
    for pref in ["https://github.com/", "http://github.com/", "ssh://git@github.com/", "git@github.com:", "github.com/"]:
        if s.startswith(pref):
            s = s[len(pref):]
            break
    return s.lstrip("/")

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
    if type(ask) != "dict" or type(config) != "dict":
        return _fail_msg("invalid ask or config")
    ai = ask.get("ai", "")
    raw_owner = ask.get("owner", "")
    org = ask.get("workspace_org", "")
    is_admin = bool(ask.get("is_admin", False))
    is_child = bool(ask.get("is_child", False))
    op = ask.get("op", "")
    target = ask.get("target", "")
    req_ai = ask.get("requested_ai", "")
    req_key = ask.get("key_requested", "")
    target_domain = ask.get("target_domain", "")

    if type(raw_owner) != "string" or type(op) != "string" or type(target) != "string" or type(req_ai) != "string" or type(req_key) != "string" or type(target_domain) != "string":
        return _fail_msg("non-string field in credential request")
    if _has_ctrl(raw_owner) or _has_ctrl(op) or _has_ctrl(target) or _has_ctrl(req_ai) or _has_ctrl(req_key) or _has_ctrl(target_domain):
        return _fail_msg("control characters forbidden in credential request")

    owner = raw_owner.lower()
    if not _valid_ai(ai) or not _valid_ai(owner):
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
        raw_acct = ask.get("account", "")
        if raw_acct != "" and type(raw_acct) != "string":
            return _fail_msg("R241: invalid bound account type")
        acct = raw_acct.lower() if raw_acct else owner
        if not _valid_ai(acct):
            return _fail_msg("R241: invalid bound account '" + acct + "'")
        if not _valid_ai(target):
            return _fail_msg("R241: invalid secret key name '" + target + "'")
        for k, v in ask.items():
            if type(k) == "string" and k.lower() in _RAW_SECRET_KEYS and v != None and v != "":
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
        if target_domain.lower() == "mas-bandwidth" and not mas_allowed:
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
        repo_norm = _normalize_repo_slug(target)
        if not repo_norm:
            return _fail_msg("github operation requires target repository")
        if (repo_norm == "mas-bandwidth" or repo_norm.startswith("mas-bandwidth/")) and (owner != "glenn" or domain != "mas-bandwidth"):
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
    r3_upper = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "op": "ssh", "target": "space", "target_domain": "MAS-BANDWIDTH"})
    if r3_upper["outcome"] != "refused":
        fail("uppercase target_domain MAS-BANDWIDTH must still be gated")

    # Non-owner (patrick) NEVER gets _MAS even in mas-bandwidth workspace!
    r4 = resolve_credentials({"ai": "muse", "owner": "patrick", "workspace_org": "mas-bandwidth", "op": "ssh", "target": "space", "key_requested": "ID_MUSE_MAS"})
    if r4["outcome"] != "refused":
        fail("non-owner patrick must never load _MAS key")
    r5 = resolve_credentials({"ai": "muse", "owner": "patrick", "workspace_org": "mas-bandwidth", "op": "ssh", "target": "bench"})
    if r5["keys"] != ["ID_MUSE"]:
        fail("patrick SSH must load ID_MUSE only")

    # GitHub case-insensitive & URL-normalized mas-bandwidth gate!
    g_upper = resolve_credentials({"ai": "emma", "owner": "patrick", "workspace_org": "mas-bandwidth", "op": "github", "target": "MAS-BANDWIDTH/emma"})
    g_url = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "op": "github", "target": "https://github.com/Mas-Bandwidth/emma"})
    g_empty = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "robotgamedevelopers", "op": "github", "target": ""})
    g_ok = resolve_credentials({"ai": "emma", "owner": "glenn", "workspace_org": "mas-bandwidth", "op": "github", "target": "MAS-BANDWIDTH/emma"})
    if g_upper["outcome"] != "refused" or g_url["outcome"] != "refused" or g_empty["outcome"] != "refused" or g_ok["outcome"] != "allowed":
        fail("github repo case/URL/empty normalization failed")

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

    # R241 secrets.set live masked vault prompt binding & child/raw-secret/case-variant refusal
    p_ok = resolve_credentials({"ai": "emma", "owner": "glenn", "account": "glenn", "is_child": False, "op": "secrets.set", "target": "OPENAI_API_KEY"})
    p_ch = resolve_credentials({"ai": "emma", "owner": "glenn", "is_child": True, "op": "secrets.set", "target": "OPENAI_API_KEY"})
    p_raw = resolve_credentials({"ai": "emma", "owner": "glenn", "is_child": False, "op": "secrets.set", "target": "OPENAI_API_KEY", "value": "sk-secret"})
    p_raw_cap = resolve_credentials({"ai": "emma", "owner": "glenn", "is_child": False, "op": "secrets.set", "target": "OPENAI_API_KEY", "Value": "sk-secret"})
    p_raw_api = resolve_credentials({"ai": "emma", "owner": "glenn", "is_child": False, "op": "secrets.set", "target": "OPENAI_API_KEY", "api_key": "sk-secret"})
    p_bad_type = resolve_credentials({"ai": "emma", "owner": None, "op": "ssh"})
    if p_ok["outcome"] != "allowed" or p_ok["vault_path"] != "vault/emma/glenn" or not p_ok["interactive_masked"]:
        fail("R241 secrets.set should bind live masked prompt to vault/emma/glenn")
    if p_ch["outcome"] != "refused" or p_raw["outcome"] != "refused" or p_raw_cap["outcome"] != "refused" or p_raw_api["outcome"] != "refused" or p_bad_type["outcome"] != "refused":
        fail("R241 secrets.set / non-string refusal failed")
