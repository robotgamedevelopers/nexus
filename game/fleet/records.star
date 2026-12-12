"""Game Layer S5: Fleet Records (retiring Go nova-config + PostgreSQL).

All 7 record kinds (machine, service, friend, harness, provider, model, rented)
stored via A2 multi-record transactions with immutable actor+reason history.
"""

KIND_ORDER = ["machine", "service", "friend", "harness", "provider", "model", "rented"]
ROLES_VALID = {"bench": True, "runner": True, "services": True}
TIERS_VALID = {"flash": True, "pro": True, "heavy": True, "frontier": True}
APIS_VALID = {"openai": True, "anthropic": True}
HARNESSES_VALID = {"opencode": True, "claude": True, "codex": True}
RENTED_PROVIDERS = {"latitude": True, "aws": True}
RENTED_MARKETS = {"on-demand": True, "spot": True}
PRICE_FROM_VALID = {"provider": True, "recalled": True}
SPEAKS = {"claude": "anthropic", "opencode": "openai", "codex": "openai"}
SPOKEN_BY = {"anthropic": ["claude"], "openai": ["opencode", "codex"]}

SCHEMAS = {
    "machine": {
        "required": ["user"],
        "defaults": {
            "address": "",
            "public": "",
            "user": "",
            "os": "",
            "arch": "",
            "cores": None,
            "roles": ["bench"],
            "routes": [],
            "runners": 0,
            "runner_scopes": "",
            "windows_runners": "",
            "windows_admin_runners": "",
            "runner_env": {},
            "note": "",
        },
        "extra": [],
    },
    "service": {
        "required": ["machine", "argv"],
        "defaults": {
            "machine": "",
            "argv": [],
            "seat": "",
            "keys": [],
            "every": 0,
            "keepalive": False,
            "enabled": True,
            "env": {},
            "log": "",
        },
        "extra": [],
    },
    "harness": {
        "required": ["display_name"],
        "defaults": {"display_name": ""},
        "extra": [],
    },
    "friend": {
        "required": ["harness"],
        "defaults": {
            "harness": "",
            "model": "",
            "pronouns": "",
            "note": "",
            "enabled": True,
        },
        "extra": ["width", "tiers"],
    },
    "provider": {
        "required": ["url", "api"],
        "defaults": {
            "url": "",
            "api": "",
            "key": "",
            "models_url": "",
            "balance_url": "",
            "concurrency": 0,
            "note": "",
            "enabled": True,
        },
        "extra": [],
    },
    "model": {
        "required": [],
        "defaults": {
            "harness": "opencode",
            "price_in": None,
            "price_out": None,
            "price_cache_read": None,
            "machine": "",
            "note": "",
            "enabled": True,
        },
        "extra": [],
    },
    "rented": {
        "required": ["provider", "purpose", "rented_by", "rented_at"],
        "defaults": {
            "provider": "",
            "provider_id": "",
            "market": "",
            "spot_request": "",
            "address": "",
            "user": "",
            "price": "",
            "price_from": "",
            "purpose": "",
            "rented_by": "",
            "rented_at": "",
            "return_by": "",
        },
        "extra": [],
    },
}

def err(code, message, fix = ""):
    return {"ok": False, "code": code, "error": message, "fix": fix}

def ok_res(payload = None):
    out = {"ok": True}
    if payload != None:
        for k, v in payload.items():
            out[k] = v
    return out

def _is_ascii_digit(ch):
    return ch >= "0" and ch <= "9"

def _is_ascii_digits(s):
    if type(s) != "string" or not s:
        return False
    for ch in s.elems():
        if not _is_ascii_digit(ch):
            return False
    return True

def _is_ascii_alnum(ch):
    return _is_ascii_digit(ch) or (ch >= "a" and ch <= "z") or (ch >= "A" and ch <= "Z")

def _is_nonneg_finite_num(v):
    t = type(v)
    if t == "int":
        return v >= 0
    if t == "float":
        return (v == v) and (v - v == 0.0) and v >= 0.0
    return False

def _has_ctrl(s):
    if type(s) != "string":
        return True
    for ch in s.elems():
        if ch < " " or ch == "\x7f":
            return True
    return False

def _days_in_month_utc(yr, mo):
    if mo in [1, 3, 5, 7, 8, 10, 12]:
        return 31
    if mo in [4, 6, 9, 11]:
        return 30
    leap = (yr % 4 == 0) and ((yr % 100 != 0) or (yr % 400 == 0))
    return 29 if leap else 28

def _is_lower_alnum_dash(s, max_len = 64):
    if type(s) != "string" or not s or len(s) > max_len:
        return False
    first = s[0]
    if not (_is_ascii_digit(first) or (first >= "a" and first <= "z")):
        return False
    for ch in s.elems():
        if not (_is_ascii_digit(ch) or (ch >= "a" and ch <= "z") or ch == "-"):
            return False
    return True

def _is_plain_word(s, max_len = 64):
    if type(s) != "string" or not s or len(s) > max_len or ".." in s:
        return False
    for i, ch in enumerate(s.elems()):
        ok = _is_ascii_alnum(ch) or ch in ["_", ".", "-"]
        if i == 0 and ch in [".", "-"]:
            return False
        if not ok:
            return False
    return True

def _is_host_addr(s):
    if type(s) != "string" or not s or len(s) > 253 or ".." in s:
        return False
    if s[0] in ["-", "."]:
        return False
    for ch in s.elems():
        if not (_is_ascii_alnum(ch) or ch in [".", ":", "%", "[", "]", "_", "-"]):
            return False
    return True

def _is_user(s):
    if type(s) != "string" or not s or len(s) > 64 or s[0] in [".", "-"] or ".." in s:
        return False
    for i, ch in enumerate(s.elems()):
        if i == len(s) - 1 and ch == "$":
            continue
        if not (_is_ascii_alnum(ch) or ch in ["_", ".", "-"]):
            return False
    return True

def _has_template_or_ctrl(s):
    if _has_ctrl(s):
        return True
    return "{{" in s or "{%" in s or "{#" in s

def _is_http_url(s):
    if type(s) != "string":
        return False
    if not (s.startswith("http://") or s.startswith("https://")):
        return False
    if len(s) < 10 or " " in s or _has_template_or_ctrl(s):
        return False
    return True

def _is_model_name(name):
    if type(name) != "string" or "/" not in name:
        return False
    parts = name.split("/", 1)
    sub = parts[1]
    if not _is_lower_alnum_dash(parts[0]) or not sub:
        return False
    if sub.startswith(".") or sub.startswith("-") or sub.startswith("/") or ".." in sub or "//" in sub:
        return False
    for ch in sub.elems():
        if not (_is_ascii_alnum(ch) or ch in ["_", ".", ":", "-", "/"]):
            return False
    return True

def _is_price(s):
    if type(s) != "string":
        return False
    if not s:
        return True
    parts = s.split(".")
    if len(parts) > 2 or not _is_ascii_digits(parts[0]) or len(parts[0]) > 6:
        return False
    if len(parts) == 2 and (not _is_ascii_digits(parts[1]) or len(parts[1]) > 4):
        return False
    return True

def _is_rfc3339_utc(s):
    if type(s) != "string" or len(s) != 20:
        return False
    if s[4] != "-" or s[7] != "-" or s[10] != "T" or s[13] != ":" or s[16] != ":" or s[19] != "Z":
        return False
    digits = s[0:4] + s[5:7] + s[8:10] + s[11:13] + s[14:16] + s[17:19]
    if not _is_ascii_digits(digits):
        return False
    yr = int(s[0:4])
    mo = int(s[5:7])
    dy = int(s[8:10])
    hr = int(s[11:13])
    mn = int(s[14:16])
    sc = int(s[17:19])
    if yr < 1970 or mo < 1 or mo > 12 or hr > 23 or mn > 59 or sc > 59:
        return False
    return dy >= 1 and dy <= _days_in_month_utc(yr, mo)

def _valid_record_name(kind, name):
    if kind == "model":
        return _is_model_name(name)
    return _is_lower_alnum_dash(name)

def _sorted_unique(items, valid_map = None):
    seen = {}
    for it in items:
        s = str(it).strip()
        if not s:
            continue
        if valid_map != None and s not in valid_map:
            return None, "invalid item '" + s + "'"
        seen[s] = True
    return sorted(seen.keys()), ""

def parse_admin_runners(text):
    if type(text) != "string":
        return None, "windows_admin_runners must be a string"
    if not text:
        return [], ""
    out = []
    seen_acct = {}
    for entry in text.split(","):
        part = entry.strip()
        if not part or "=" not in part:
            return None, "windows_admin_runners wants <url>=<account>:<label>[@set]"
        left, right = part.split("=", 1)
        if not right or ":" not in right:
            return None, "windows_admin_runners missing :<label>"
        acct_and_rest = right.split("@", 1)[0]
        acct = acct_and_rest.split(":", 1)[0].strip()
        if not _is_user(acct):
            return None, "invalid admin runner account '" + acct + "'"
        low = acct.lower()
        if low in seen_acct:
            return None, "duplicate admin runner account '" + acct + "'"
        seen_acct[low] = True
        out.append({"scope": left.strip(), "account": acct, "raw": part})
    return out, ""

def _check_machine(row, all_machines, op):
    if type(row["address"]) != "string" or (row["address"] and (not _is_host_addr(row["address"]) or _has_template_or_ctrl(row["address"]))):
        return err("bad_machine", "machine " + row["name"] + ": invalid address '" + str(row["address"]) + "'", "provide plain host or IP")
    if not _is_user(row["user"]) or _has_template_or_ctrl(row["user"]):
        return err("bad_machine", "machine " + row["name"] + ": invalid user '" + str(row["user"]) + "'", "provide plain login name")
    for w in ["os", "arch"]:
        if type(row[w]) != "string" or (row[w] and not _is_plain_word(row[w])):
            return err("bad_machine", "machine " + row["name"] + ": " + w + " must be one plain word", "set --" + w)
    if row["cores"] != None and (type(row["cores"]) != "int" or row["cores"] < 1):
        return err("bad_cores", "machine " + row["name"] + ": cores must be a positive integer", "set --cores >= 1")
    if type(row["runners"]) != "int" or row["runners"] < 0:
        return err("bad_runners", "machine " + row["name"] + ": runners must be a non-negative integer", "set --runners >= 0")
    if type(row["roles"]) != "list":
        return err("bad_roles", "machine " + row["name"] + ": roles must be a list", "use comma list of bench,runner,services")
    roles, rerr = _sorted_unique(row["roles"], ROLES_VALID)
    if roles == None:
        return err("bad_roles", "machine " + row["name"] + ": " + rerr, "use comma list of bench,runner,services")
    row["roles"] = roles
    admins, aerr = parse_admin_runners(row["windows_admin_runners"])
    if admins == None:
        return err("bad_admin_runners", "machine " + row["name"] + ": " + aerr, "fix --windows_admin_runners")
    for a in admins:
        if a["account"].lower() == row["user"].lower():
            return err("admin_user_clash", "machine " + row["name"] + ": admin runner account equals machine user", "use a dedicated runner account")
        for other in all_machines:
            if other["name"] == row["name"]:
                continue
            other_admins, _ = parse_admin_runners(other.get("windows_admin_runners", ""))
            if other_admins != None:
                for oa in other_admins:
                    if oa["account"].lower() == a["account"].lower():
                        return err("admin_fleet_clash", "admin runner account '" + a["account"] + "' also used on " + other["name"], "assign unique admin runner account")
    return ok_res()

def _check_service(row, machines_by_name):
    if type(row["machine"]) != "string" or row["machine"] not in machines_by_name:
        return err("missing_ref", "service " + row["name"] + ": unknown machine '" + str(row["machine"]) + "'", "add machine first")
    argv = row["argv"]
    if type(argv) != "list" or len(argv) == 0:
        return err("bad_argv", "service " + row["name"] + ": argv must be non-empty list", "provide --argv")
    for tok in argv:
        if _has_template_or_ctrl(str(tok)):
            return err("template_refused", "service " + row["name"] + ": argv contains disallowed template/control markers", "remove {{ {% {#")
    if type(row["every"]) != "int" or row["every"] < 0:
        return err("bad_schedule", "service " + row["name"] + ": every must be a non-negative integer", "set --every >= 0")
    every = row["every"]
    if type(row["keepalive"]) != "bool":
        return err("bad_schedule", "service " + row["name"] + ": keepalive must be a bool", "set --keepalive True or False")
    keepalive = row["keepalive"]
    if every > 0 and keepalive:
        return err("bad_schedule", "service " + row["name"] + ": cannot set both --every and --keepalive", "pick one")
    if every == 0 and not keepalive:
        return err("bad_schedule", "service " + row["name"] + ": want --every > 0 or --keepalive True", "pick one")
    if type(row["keys"]) != "list":
        return err("bad_keys", "service " + row["name"] + ": keys must be a list of secret names", "pass list of secret names")
    for k in row["keys"]:
        if not _is_plain_word(k, 128):
            return err("bad_secret_name", "service " + row["name"] + ": invalid key name", "pass vault secret name")
    if type(row["seat"]) != "string" or (row["seat"] and not _is_plain_word(row["seat"])):
        return err("bad_seat", "service " + row["name"] + ": invalid seat", "use plain seat name")
    if len(row["keys"]) > 0 and not row["seat"]:
        return err("missing_seat", "service " + row["name"] + ": keys require --seat", "set --seat")
    return ok_res()

def _check_provider(row):
    if not _is_http_url(row["url"]):
        return err("bad_url", "provider " + row["name"] + ": url must be http/https", "set valid --url")
    if type(row["models_url"]) != "string" or (row["models_url"] and not _is_http_url(row["models_url"])):
        return err("bad_url", "provider " + row["name"] + ": models_url must be http/https", "set valid --models_url")
    if type(row["balance_url"]) != "string" or (row["balance_url"] and not _is_http_url(row["balance_url"])):
        return err("bad_url", "provider " + row["name"] + ": balance_url must be http/https", "set valid --balance_url")
    if type(row["api"]) != "string" or row["api"] not in APIS_VALID:
        return err("bad_api", "provider " + row["name"] + ": api must be openai or anthropic", "set --api")
    if type(row["concurrency"]) != "int" or row["concurrency"] < 0:
        return err("bad_concurrency", "provider " + row["name"] + ": concurrency must be >= 0", "set --concurrency >= 0")
    if type(row["key"]) != "string" or (row["key"] and not _is_plain_word(row["key"], 128)):
        return err("bad_secret_name", "provider " + row["name"] + ": key must be a secret name, never secret bytes", "pass vault secret name")
    return ok_res()

def _check_model(row, providers_by_name, machines_by_name):
    prov_name = row["name"].split("/", 1)[0]
    if prov_name not in providers_by_name:
        return err("missing_provider", "model " + row["name"] + ": unknown provider '" + prov_name + "'", "add provider first")
    if type(row["harness"]) != "string" or row["harness"] not in HARNESSES_VALID:
        return err("bad_harness", "model " + row["name"] + ": invalid harness", "use opencode, claude, or codex")
    prov = providers_by_name[prov_name]
    if SPEAKS[row["harness"]] != prov["api"]:
        return err("api_mismatch", "model " + row["name"] + ": harness " + row["harness"] + " speaks " + SPEAKS[row["harness"]] + " while provider speaks " + prov["api"],
                   "use --harness " + ",".join(SPOKEN_BY[prov["api"]]))
    if type(row["machine"]) != "string" or (row["machine"] and row["machine"] not in machines_by_name):
        return err("missing_machine", "model " + row["name"] + ": unknown machine '" + str(row["machine"]) + "'", "clear --machine or add machine")
    for pf in ["price_in", "price_out", "price_cache_read"]:
        if row[pf] != None and not _is_nonneg_finite_num(row[pf]):
            return err("bad_price", "model " + row["name"] + ": " + pf + " must be a non-negative finite number", "set --" + pf + " >= 0")
    return ok_res()

def _check_friend(row):
    if type(row["harness"]) != "string" or not row["harness"]:
        return err("bad_friend", "friend " + row["name"] + ": requires harness", "set --harness")
    if "width" in row and row["width"] != None and (type(row["width"]) != "int" or row["width"] < 1):
        return err("bad_width", "friend " + row["name"] + ": width must be >= 1", "set --width >= 1")
    if "tiers" in row and row["tiers"] != None:
        if type(row["tiers"]) != "list":
            return err("bad_tiers", "friend " + row["name"] + ": tiers must be a list", "choose from flash,pro,heavy,frontier")
        tiers, terr = _sorted_unique(row["tiers"], TIERS_VALID)
        if tiers == None or len(tiers) == 0:
            return err("bad_tiers", "friend " + row["name"] + ": invalid tiers", "choose from flash,pro,heavy,frontier")
        row["tiers"] = tiers
    return ok_res()

def _check_rented(row, op, cur_row):
    for sf in ["provider", "provider_id", "market", "spot_request", "purpose", "rented_by", "return_by", "price_from"]:
        if type(row[sf]) != "string":
            return err("bad_rented", "rented " + row["name"] + ": " + sf + " must be a string", "pass string for --" + sf)
    if row["provider"] not in RENTED_PROVIDERS:
        return err("bad_rented", "rented " + row["name"] + ": provider must be latitude or aws", "set --provider")
    if row["provider"] == "aws" and row["market"] not in RENTED_MARKETS:
        return err("bad_rented", "rented " + row["name"] + ": aws machine requires market on-demand or spot", "set --market")
    if row["provider"] != "aws" and row["market"]:
        return err("bad_rented", "rented " + row["name"] + ": market only applies to aws", "clear --market")
    if row["spot_request"] and row["market"] != "spot":
        return err("bad_rented", "rented " + row["name"] + ": spot_request requires market spot", "set --market spot")
    if not _is_rfc3339_utc(row["rented_at"]):
        return err("bad_time", "rented " + row["name"] + ": rented_at must be RFC3339 YYYY-MM-DDTHH:MM:SSZ", "set --rented_at")
    if row["return_by"]:
        if not _is_rfc3339_utc(row["return_by"]):
            return err("bad_time", "rented " + row["name"] + ": return_by must be RFC3339 UTC", "set --return_by")
        if row["return_by"] < row["rented_at"]:
            return err("bad_time", "rented " + row["name"] + ": return_by is before rented_at", "use later return_by")
    if not _is_price(row["price"]):
        return err("bad_price", "rented " + row["name"] + ": invalid price format", "use decimal dollars like 1.25")
    if (row["price"] == "") != (row["price_from"] == ""):
        return err("bad_price", "rented " + row["name"] + ": price and price_from go together", "set both or neither")
    if row["price_from"] and row["price_from"] not in PRICE_FROM_VALID:
        return err("bad_price", "rented " + row["name"] + ": price_from must be provider or recalled", "set --price_from")
    if op == "set" and cur_row != None:
        held = bool(cur_row["provider_id"] or cur_row["spot_request"])
        if held:
            if row["provider"] != cur_row["provider"] or row["market"] != cur_row["market"]:
                return err("rented_handle_locked", "rented " + row["name"] + " still holds billing handles; provider and market cannot change", "clear handles via teardown first")
            for f in ["provider_id", "spot_request"]:
                if cur_row[f] and row[f] and row[f] != cur_row[f]:
                    return err("rented_handle_locked", "rented " + row["name"] + " handle '" + f + "' cannot be replaced while non-empty", "clear handle '' once gone at provider")
    return ok_res()

def _map_by_name(rows):
    return {r["name"]: r for r in rows}

def _build_after(kind, name, cur_row, given, op):
    schema = SCHEMAS[kind]
    base = dict(schema["defaults"])
    if op == "set" and cur_row != None:
        for k, v in cur_row.items():
            base[k] = v
    base["name"] = name
    for k, v in given.items():
        if type(k) != "string" or (k not in schema["defaults"] and k not in schema["extra"]):
            return None, err("unknown_field", "unknown field '" + str(k) + "' for kind " + kind, "check schema fields")
        base[k] = v
    if op == "add":
        for req in schema["required"]:
            if req not in given or given[req] in ["", None, []]:
                return None, err("missing_field", kind + " " + name + ": missing required field '" + req + "'", "provide --" + req)
    return base, ok_res()

def api_list(kind):
    if type(kind) != "string" or kind not in SCHEMAS:
        return err("unknown_kind", "unknown record kind '" + str(kind) + "'", "use one of " + ",".join(KIND_ORDER))
    return ok_res({"kind": kind, "items": host_store_list(kind)})

def api_show(kind, name):
    if type(kind) != "string" or kind not in SCHEMAS:
        return err("unknown_kind", "unknown record kind '" + str(kind) + "'", "use one of " + ",".join(KIND_ORDER))
    if type(name) != "string":
        return err("bad_name", "invalid " + kind + " name '" + str(name) + "'", "pass string name")
    row = host_store_get(kind, name)
    if row == None:
        return err("not_found", kind + " '" + name + "' not found", "check " + kind + " list")
    return ok_res({"kind": kind, "row": row})

def api_history(kind = "", name = "", since_ms = 0, max_count = 20, after_rev = 0):
    if type(kind) != "string" or (kind and kind not in SCHEMAS):
        return err("unknown_kind", "unknown record kind '" + str(kind) + "'", "use one of " + ",".join(KIND_ORDER))
    if type(name) != "string":
        return err("bad_name", "invalid name '" + str(name) + "'", "pass string name")
    data = host_store_history(kind, name, since_ms, max_count, after_rev)
    return ok_res(data)

def api_write(req):
    if type(req) != "dict":
        return err("bad_request", "write request must be a dict", "pass request dict")
    kind = req.get("kind", "")
    op = req.get("op", "")
    name = req.get("name", "")
    actor = req.get("actor", "")
    reason = req.get("reason", "")
    given = req.get("fields", {})
    dry_run = bool(req.get("dry_run", False))

    if type(kind) != "string" or kind not in SCHEMAS:
        return err("unknown_kind", "unknown kind '" + str(kind) + "'", "use one of " + ",".join(KIND_ORDER))
    if type(op) != "string" or op not in ["add", "set", "remove"]:
        return err("bad_op", "write op must be add, set, or remove", "choose valid op")
    if not _valid_record_name(kind, name):
        return err("bad_name", "invalid " + kind + " name '" + str(name) + "'", "use lowercase letters, digits, '-'")
    if type(actor) != "string" or not actor or not actor.strip():
        return err("missing_actor", "--actor is required for audit history", "pass --actor <ai>")
    if _has_ctrl(reason):
        return err("bad_reason", "--reason must be single-line text without control characters", "remove line breaks and control chars")
    if type(given) != "dict":
        return err("bad_fields", "fields must be a dict", "pass field dictionary")

    fault = host_fault_mode()
    grant = "registry." + kind + "." + op
    if fault != "unauthwrite" and not host_has_grant(actor, grant):
        return err("forbidden", actor + " lacks capability '" + grant + "'", "grant " + grant + " or use admin")

    cur = host_store_get(kind, name)
    if op == "add" and cur != None:
        return err("already_exists", kind + " '" + name + "' already exists", "use set instead of add")
    if op != "add" and cur == None:
        return err("not_found", kind + " '" + name + "' not found", "check " + kind + " list")
    if op == "set" and len(given) == 0:
        return err("no_fields", "no fields given to set", "pass at least one field")

    machines = host_store_list("machine")
    providers = host_store_list("provider")
    models = host_store_list("model")
    services = host_store_list("service")
    machines_map = _map_by_name(machines)
    providers_map = _map_by_name(providers)

    if op == "remove":
        if kind == "rented" and (cur["provider_id"] or cur["spot_request"]):
            return err("rented_billing_open", "rented " + name + " still holds active billing handles", "return box and clear handles first")
        if kind == "machine":
            for s in services:
                if s["machine"] == name:
                    return err("in_use", "machine " + name + " still hosts service '" + s["name"] + "'", "remove service first")
            for m in models:
                if m["machine"] == name:
                    return err("in_use", "machine " + name + " still serves model '" + m["name"] + "'", "clear model machine first")
        if kind == "provider":
            for m in models:
                if m["name"].startswith(name + "/"):
                    return err("in_use", "provider " + name + " still owns model '" + m["name"] + "'", "remove model first")
        commit_res = host_store_commit([{"op": "remove", "kind": kind, "name": name, "after": None}], actor, reason, dry_run)
        return ok_res({"op": op, "kind": kind, "name": name, "rev": commit_res["rev"], "dry_run": dry_run})

    after, bst = _build_after(kind, name, cur, given, op)
    if not bst["ok"]:
        return bst

    if kind == "machine":
        chk = _check_machine(after, machines, op)
    elif kind == "service":
        chk = _check_service(after, machines_map)
    elif kind == "provider":
        chk = _check_provider(after)
    elif kind == "model":
        chk = _check_model(after, providers_map, machines_map)
    elif kind == "friend":
        chk = _check_friend(after)
    elif kind == "harness":
        chk = ok_res() if after["display_name"] else err("bad_harness", "display_name required", "set display_name")
    else:
        chk = _check_rented(after, op, cur)
    if not chk["ok"]:
        return chk

    if kind == "provider" and op == "set":
        for m in models:
            if m["name"].startswith(name + "/") and SPEAKS[m["harness"]] != after["api"]:
                return err("api_conflict", "provider " + name + " still has model '" + m["name"] + "' using incompatible harness", "remove or update models first")

    if op == "set" and cur == after:
        return ok_res({"op": "set", "kind": kind, "name": name, "changed": "none", "rev": "unchanged"})

    commit_res = host_store_commit([{"op": op, "kind": kind, "name": name, "after": after}], actor, reason, dry_run)
    return ok_res({"op": op, "kind": kind, "name": name, "rev": commit_res["rev"], "row": after, "dry_run": dry_run})

def walk_init_grants():
    host_grants_set("admin", ["admin"])
    host_grants_set("ai_grant", ["registry.machine.add", "registry.machine.set", "registry.rented.add", "registry.rented.set"])
    host_grants_set("ai_plain", [])
    return True

def _assert(cond, msg):
    if not cond:
        fail(msg)

def test_records():
    host_store_reset()
    host_grants_set("admin", ["admin"])
    host_grants_set("emma", ["registry.machine.set", "registry.friend.set"])
    host_grants_set("reader", [])

    # Unauth write refused
    unauth = api_write({"actor": "reader", "kind": "machine", "op": "add", "name": "b1", "reason": "test", "fields": {"user": "glenn"}})
    _assert(not unauth["ok"] and unauth["code"] == "forbidden", "unauth add must be refused")

    # Add machine, service, provider, model, friend, harness, rented
    _assert(api_write({"actor": "admin", "kind": "machine", "op": "add", "name": "b1", "reason": "init", "fields": {"user": "glenn", "address": "10.0.0.10", "os": "linux", "arch": "amd64", "cores": 32}}), "add machine")
    _assert(api_write({"actor": "admin", "kind": "service", "op": "add", "name": "worker", "reason": "init", "fields": {"machine": "b1", "argv": ["/bin/worker"], "keepalive": True}})["ok"], "add service")
    _assert(not api_write({"actor": "admin", "kind": "service", "op": "add", "name": "bad-svc", "reason": "bad", "fields": {"machine": "b1", "argv": ["/bin/x"], "every": 10, "keepalive": True}})["ok"], "every + keepalive refused")
    _assert(api_write({"actor": "admin", "kind": "provider", "op": "add", "name": "anthropic", "reason": "init", "fields": {"url": "https://api.anthropic.com", "api": "anthropic", "key": "ANTHROPIC_KEY"}})["ok"], "add provider")
    _assert(api_write({"actor": "admin", "kind": "model", "op": "add", "name": "anthropic/claude-sonnet", "reason": "init", "fields": {"harness": "claude", "machine": "b1"}})["ok"], "add model")
    _assert(not api_write({"actor": "admin", "kind": "model", "op": "add", "name": "anthropic/bad-h", "reason": "bad", "fields": {"harness": "codex"}})["ok"], "codex cannot speak anthropic")
    _assert(api_write({"actor": "admin", "kind": "harness", "op": "add", "name": "claude", "reason": "init", "fields": {"display_name": "Claude Code"}})["ok"], "add harness")
    _assert(api_write({"actor": "admin", "kind": "friend", "op": "add", "name": "emma", "reason": "init", "fields": {"harness": "antigravity", "width": 2, "tiers": ["pro"]}})["ok"], "add friend")
    _assert(api_write({"actor": "admin", "kind": "rented", "op": "add", "name": "spot-1", "reason": "burst", "fields": {"provider": "aws", "market": "spot", "spot_request": "sir-123", "provider_id": "i-999", "price": "1.50", "price_from": "provider", "purpose": "test", "rented_by": "emma", "rented_at": "2026-12-06T00:00:00Z", "return_by": "2026-12-06T06:00:00Z"}})["ok"], "add rented")

    # Rented handle lock & machine remove guard
    _assert(api_write({"actor": "admin", "kind": "rented", "op": "remove", "name": "spot-1", "reason": "cleanup"})["code"] == "rented_billing_open", "cannot remove active rented")
    _assert(api_write({"actor": "admin", "kind": "machine", "op": "remove", "name": "b1", "reason": "rm"})["code"] == "in_use", "cannot remove machine with service")

    # Granted write + dry_run + unchanged no-op + history pagination
    dry = api_write({"actor": "emma", "kind": "machine", "op": "set", "name": "b1", "reason": "plan", "dry_run": True, "fields": {"note": "test-note"}})
    _assert(dry["ok"] and dry["dry_run"], "dry_run succeeds")
    _assert(api_show("machine", "b1")["row"]["note"] == "", "dry_run leaves store unchanged")
    _assert(api_write({"actor": "emma", "kind": "machine", "op": "set", "name": "b1", "reason": "update", "fields": {"note": "bench"}})["ok"], "granted set succeeds")
    noop = api_write({"actor": "emma", "kind": "machine", "op": "set", "name": "b1", "reason": "same", "fields": {"note": "bench"}})
    _assert(noop["rev"] == "unchanged", "identical set skips history")

    hist = api_history("machine", "b1", max_count = 1, after_rev = 0)
    _assert(hist["ok"] and len(hist["items"]) == 1 and hist["more"] and hist["items"][0]["actor"] == "emma", "history --max pagination works")
    # Security & edge-case regressions: ANSI/C0 ctrl, model path traversal, negative every/concurrency,
    # invalid calendar dates, Unicode digits/homoglyphs, and provider secondary URLs.
    _assert(not _is_model_name("openai/../../etc/passwd") and not _is_model_name("openai//gpt"), "model subpath traversal refused")
    _assert(_has_template_or_ctrl("hello\x1b[31mred") and _has_template_or_ctrl("bell\x07") and _has_template_or_ctrl("del\x7f"), "C0/ESC/DEL control chars refused")
    _assert(not _is_rfc3339_utc("2026-02-31T00:00:00Z") and not _is_rfc3339_utc("2026-04-31T00:00:00Z"), "impossible calendar dates refused")
    _assert(not _is_rfc3339_utc("\u00b2026-12-06T00:00:00Z") and not _is_price("\u00b2.50"), "Unicode superscript digits refused")
    _assert(not _is_host_addr("b\u00b2.local") and not _is_host_addr("a..b.local"), "Unicode hostname and empty DNS label refused")
    neg_svc = api_write({"actor": "admin", "kind": "service", "op": "add", "name": "neg-svc", "reason": "test",
                         "fields": {"machine": "b1", "argv": ["/bin/true"], "every": -5, "keepalive": False}})
    _assert(not neg_svc["ok"] and neg_svc["code"] == "bad_schedule", "negative service every refused")
    neg_prov = api_write({"actor": "admin", "kind": "provider", "op": "add", "name": "neg-prov", "reason": "test",
                          "fields": {"url": "https://api.example.test", "api": "openai", "concurrency": -1}})
    _assert(not neg_prov["ok"] and neg_prov["code"] == "bad_concurrency", "negative provider concurrency refused")
    bad_murl = api_write({"actor": "admin", "kind": "provider", "op": "add", "name": "bad-murl", "reason": "test",
                          "fields": {"url": "https://api.example.test", "api": "openai", "models_url": "file:///etc/passwd"}})
    _assert(not bad_murl["ok"] and bad_murl["code"] == "bad_url", "non-http models_url refused")
    _assert(api_write({"actor": "admin", "kind": "provider", "op": "add", "name": "oai", "reason": "seed",
                       "fields": {"url": "https://api.openai.com/v1", "api": "openai"}})["ok"], "seed provider for model price check")
    for bad_p in [float("nan"), float("inf"), float("-inf"), -1.0, "bad"]:
        bm = api_write({"actor": "admin", "kind": "model", "op": "add", "name": "oai/bad-p", "reason": "test",
                        "fields": {"harness": "opencode", "price_in": bad_p}})
        _assert(not bm["ok"] and bm["code"] == "bad_price", "NaN/Inf/negative/non-numeric model price_in refused")
    for bad_w in [float("nan"), float("inf"), "abc", "\u00b2", True, 0, -2]:
        bf = api_write({"actor": "admin", "kind": "friend", "op": "add", "name": "bad-w", "reason": "test",
                        "fields": {"harness": "claude", "width": bad_w}})
        _assert(not bf["ok"] and bf["code"] == "bad_width", "invalid/NaN/Inf/bool friend width refused without crash")
    bad_addr = api_write({"actor": "admin", "kind": "machine", "op": "add", "name": "bad-addr", "reason": "test",
                          "fields": {"user": "nova", "address": 123}})
    _assert(not bad_addr["ok"] and bad_addr["code"] == "bad_machine", "non-string machine address refused without crash")
    bad_cores = api_write({"actor": "admin", "kind": "machine", "op": "add", "name": "bad-cores", "reason": "test",
                           "fields": {"user": "nova", "cores": -4}})
    _assert(not bad_cores["ok"] and bad_cores["code"] == "bad_cores", "negative machine cores refused")
    bad_keys = api_write({"actor": "admin", "kind": "service", "op": "add", "name": "bad-keys", "reason": "test",
                          "fields": {"machine": "b1", "argv": ["/bin/true"], "keepalive": True, "keys": 123}})
    _assert(not bad_keys["ok"] and bad_keys["code"] == "bad_keys", "non-list service keys refused without crash")
    bad_rsn = api_write({"actor": "admin", "kind": "machine", "op": "add", "name": "bad-rsn", "reason": "hi\x1b[31m",
                         "fields": {"user": "nova"}})
    _assert(not bad_rsn["ok"] and bad_rsn["code"] == "bad_reason", "ESC control char in reason refused")
    # Cold-review hardening regressions: unhashable rented fields, non-bool keepalive, falsy non-strings, api_* non-strings.
    bad_rent_list = api_write({"actor": "admin", "kind": "rented", "op": "add", "name": "bad-rent-l", "reason": "test",
                               "fields": {"provider": ["aws"], "purpose": "test", "rented_by": "emma", "rented_at": "2026-12-06T00:00:00Z"}})
    _assert(not bad_rent_list["ok"] and bad_rent_list["code"] == "bad_rented", "unhashable rented provider refused without crash")
    bad_rent_rby = api_write({"actor": "admin", "kind": "rented", "op": "add", "name": "bad-rent-rby", "reason": "test",
                              "fields": {"provider": "latitude", "purpose": "test", "rented_by": "emma",
                                         "rented_at": "2026-12-06T00:00:00Z", "return_by": False}})
    _assert(not bad_rent_rby["ok"] and bad_rent_rby["code"] == "bad_rented", "falsy non-string return_by refused")
    bad_ka = api_write({"actor": "admin", "kind": "service", "op": "add", "name": "bad-ka", "reason": "test",
                        "fields": {"machine": "b1", "argv": ["/bin/true"], "keepalive": "false"}})
    _assert(not bad_ka["ok"] and bad_ka["code"] == "bad_schedule", "string 'false' keepalive refused cleanly")
    bad_falsy_addr = api_write({"actor": "admin", "kind": "machine", "op": "add", "name": "bad-faddr", "reason": "test",
                                "fields": {"user": "nova", "address": False}})
    _assert(not bad_falsy_addr["ok"] and bad_falsy_addr["code"] == "bad_machine", "falsy non-string machine address refused")
    bad_falsy_murl = api_write({"actor": "admin", "kind": "provider", "op": "add", "name": "bad-fmurl", "reason": "test",
                                "fields": {"url": "https://api.example.test", "api": "openai", "models_url": False}})
    _assert(not bad_falsy_murl["ok"] and bad_falsy_murl["code"] == "bad_url", "falsy non-string provider models_url refused")
    _assert(not api_list(["machine"])["ok"] and not api_show("machine", 123)["ok"] and not api_history(123)["ok"],
            "non-string/unhashable api_list/show/history inputs refused cleanly")
    return True
