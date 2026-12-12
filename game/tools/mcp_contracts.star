"""Game Layer S4: MCP tool schemas, spoof/frame validation, R241 nexus_secrets set prompt, and R242 nexus_session_open."""

SPOOF_KEYS = {
    "caller": True,
    "ai": True,
    "ai_name": True,
    "caller_ai": True,
    "account": True,
    "owner": True,
    "is_admin": True,
    "admin": True,
    "session_id": True,
    "workspace_org": True,
    "is_child": True,
    "identity": True,
    "focus_steal": True,
    "auto_close_on_turn_end": True,
}

RAW_SECRET_ARG_KEYS = [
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

_BAD_CTRL = "\u0000\u0001\u0002\u0003\u0004\u0005\u0006\u0007\u0008\u0009\u000a\u000b\u000c\u000d\u000e\u000f\u0010\u0011\u0012\u0013\u0014\u0015\u0016\u0017\u0018\u0019\u001a\u001b\u001c\u001d\u001e\u001f\u007f"

MCP_TOOL_SCHEMAS = {
    "nexus_secrets": {
        "required": ["action"],
        "props": {
            "action": {"type": "string", "enum": ["names", "init", "seat add", "seat list", "seat remove", "set", "grant", "exec"]},
            "name": {"type": "string", "min_len": 1, "max_len": 128, "no_ctrl": True},
            "seat": {"type": "string", "min_len": 1, "max_len": 64, "no_ctrl": True},
            "publicKey": {"type": "string", "min_len": 1, "max_len": 512, "no_ctrl": True},
            "names": {"type": "list_str"},
            "only": {"type": "list_str"},
            "command": {"type": "list_str"},
            "cwd": {"type": "string", "min_len": 1, "max_len": 1024, "no_ctrl": True},
            "timeoutSeconds": {"type": "int", "min": 1, "max": 3600},
        },
    },
    "nexus_session_open": {
        "required": ["name", "brief"],
        "props": {
            "name": {"type": "string", "min_len": 1, "max_len": 64},
            "brief": {"type": "string", "min_len": 1, "max_len": 65536},
        },
    },
    "nexus_ssh": {
        "required": ["action", "host"],
        "props": {
            "action": {"type": "string", "enum": ["run", "wait", "copy_to", "copy_from"]},
            "host": {"type": "string", "min_len": 1, "max_len": 128, "no_ctrl": True},
            "command": {"type": "string", "min_len": 1, "max_len": 65536},
            "job": {"type": "string", "min_len": 1, "max_len": 128, "no_ctrl": True},
            "timeoutSeconds": {"type": "int", "min": 1, "max": 7200},
            "path": {"type": "string", "min_len": 1, "max_len": 1024, "no_ctrl": True},
            "remote": {"type": "string", "min_len": 1, "max_len": 1024, "no_ctrl": True},
        },
    },
    "nexus_github": {
        "required": ["args"],
        "props": {
            "args": {"type": "list_str", "min_items": 1},
            "timeoutSeconds": {"type": "int", "min": 1, "max": 3600},
        },
    },
    "nexus_own": {
        "required": ["action"],
        "props": {
            "action": {"type": "string", "enum": ["declare", "release", "list"]},
            "id": {"type": "string", "min_len": 1, "max_len": 128, "no_ctrl": True},
            "what": {"type": "string", "min_len": 1, "max_len": 1024},
            "until": {"type": "string", "min_len": 1, "max_len": 128, "no_ctrl": True},
            "how_to_stop": {"type": "string", "min_len": 1, "max_len": 1024},
        },
    },
    "nexus_reserve": {
        "required": ["action"],
        "props": {
            "action": {"type": "string", "enum": ["acquire", "renew", "release"]},
            "slots": {"type": "int", "min": 1, "max": 64},
            "exclusive": {"type": "bool"},
            "minutes": {"type": "int", "min": 1, "max": 180},
            "waitSeconds": {"type": "int", "min": 0, "max": 600},
            "lease": {"type": "string", "min_len": 1, "max_len": 128, "no_ctrl": True},
        },
    },
    "nexus_bus_send": {
        "required": ["to", "subject", "body"],
        "props": {
            "to": {"type": "string", "min_len": 1, "max_len": 64, "no_ctrl": True},
            "subject": {"type": "string", "min_len": 1, "max_len": 256, "no_ctrl": True},
            "body": {"type": "string", "min_len": 1, "max_len": 65536},
            "re": {"type": "string", "min_len": 1, "max_len": 128, "no_ctrl": True},
        },
    },
}

def _has_nul(s):
    return "\x00" in s

def _has_ctrl(s):
    for i in range(len(_BAD_CTRL)):
        if _BAD_CTRL[i] in s:
            return True
    return False

def _valid_token(tok, max_len = 64):
    if type(tok) != "string" or len(tok) == 0 or len(tok) > max_len or _has_nul(tok) or ".." in tok:
        return False
    allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-"
    if tok[0] == "." or tok[0] == "-":
        return False
    for i in range(len(tok)):
        if allowed.find(tok[i]) < 0:
            return False
    return True

def _ascii_lower_and_check_printable(raw):
    if type(raw) != "string":
        return None
    alpha = "abcdefghijklmnopqrstuvwxyz"
    ALPHA = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    trimmed = raw.strip()
    out = ""
    for i in range(len(trimmed)):
        ch = trimmed[i]
        if ch < " " or ch == "\x7f":
            return None
        idx = ALPHA.find(ch)
        if idx >= 0:
            out += alpha[idx]
        elif ch <= "~":
            out += ch
        else:
            return None
    return out

def _valid_caller(caller):
    if type(caller) != "dict":
        return False, "", "", ""
    ai = caller.get("ai", "")
    raw_owner = caller.get("owner", "")
    raw_acct = caller.get("account", "")
    if type(raw_owner) != "string" or (raw_acct != "" and type(raw_acct) != "string"):
        return False, "", "", ""
    acct = raw_acct if raw_acct else raw_owner
    sid = caller.get("session_id", "")
    if not _valid_token(ai, 64) or not _valid_token(acct.lower(), 64) or type(sid) != "string" or len(sid) == 0 or _has_ctrl(sid):
        return False, "", "", ""
    return True, ai, acct.lower(), sid

def validate_mcp_tool_call(caller, tool, args):
    """Validates MCP tool schema, additionalProperties:false, NUL/control-char guards, and caller-spoof prohibition."""
    ok_c, ai, acct, sid = _valid_caller(caller)
    if not ok_c:
        return {"ok": False, "refused": True, "reason": "MCP REFUSED: invalid server-bound caller context"}
    if type(tool) != "string" or tool not in MCP_TOOL_SCHEMAS:
        return {"ok": False, "refused": True, "reason": "MCP REFUSED: unknown tool '" + str(tool) + "'"}
    if type(args) != "dict":
        return {"ok": False, "refused": True, "reason": "MCP REFUSED: tool arguments must be a JSON object"}

    schema = MCP_TOOL_SCHEMAS[tool]
    props = schema["props"]
    act = args.get("action", "")

    for k in args.keys():
        if type(k) != "string":
            return {"ok": False, "refused": True, "reason": "MCP REFUSED: non-string argument key"}
        kl = k.lower()
        if kl in SPOOF_KEYS:
            return {
                "ok": False,
                "refused": True,
                "capability": tool + ".spoof",
                "reason": "SEC REFUSED: caller identity or session-control field '" + k + "' cannot appear in tool arguments",
            }
        if tool == "nexus_secrets" and type(act) == "string" and act == "set" and kl in RAW_SECRET_ARG_KEYS:
            return {
                "ok": False,
                "refused": True,
                "capability": "secrets.set",
                "reason": "SEC REFUSED: R241 forbids passing raw secret bytes in nexus_secrets(action='set')",
            }
        if k not in props:
            return {"ok": False, "refused": True, "reason": "MCP REFUSED: unknown argument '" + k + "' for " + tool}

    for req_k in schema["required"]:
        if req_k not in args:
            return {"ok": False, "refused": True, "reason": "MCP REFUSED: missing required argument '" + req_k + "'"}

    for k, v in args.items():
        spec = props[k]
        kind = spec["type"]
        if kind == "string":
            if type(v) != "string" or _has_nul(v):
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' must be a NUL-free string"}
            if spec.get("no_ctrl", False) and _has_ctrl(v):
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' must not contain control characters"}
            if "min_len" in spec and len(v) < spec["min_len"]:
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' shorter than minimum length"}
            if "max_len" in spec and len(v) > spec["max_len"]:
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' exceeds maximum length"}
            if "enum" in spec and v not in spec["enum"]:
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: unsupported '" + k + "' value '" + v + "'"}
        elif kind == "int":
            if type(v) != "int":
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' must be an integer"}
            if ("min" in spec and v < spec["min"]) or ("max" in spec and v > spec["max"]):
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' out of bounds"}
        elif kind == "bool":
            if type(v) != "bool":
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' must be a boolean"}
        elif kind == "list_str":
            if type(v) != "list":
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' must be a string list"}
            if "min_items" in spec and len(v) < spec["min_items"]:
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' requires at least 1 item"}
            for item in v:
                if type(item) != "string" or _has_nul(item):
                    return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' items must be NUL-free strings"}
            if tool == "nexus_github" and k == "args" and len(v) > 0 and len(v[0].strip()) == 0:
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: nexus_github args[0] must be non-empty"}

    return {"ok": True, "tool": tool, "ai": ai, "account": acct, "session_id": sid}

def decide_secrets_set_prompt(caller, args, prompt_result = None):
    """R241 + R240: nexus_secrets(action='set', name=...) live masked AskCard vault entry contract."""
    v = validate_mcp_tool_call(caller, "nexus_secrets", args)
    if not v["ok"]:
        return v
    if args.get("action", "") != "set":
        return {"ok": False, "refused": True, "reason": "decide_secrets_set_prompt handles action='set' only"}
    if bool(caller.get("is_child", False)):
        return {
            "ok": False,
            "refused": True,
            "capability": "secrets.set",
            "reason": "refused: child subagents cannot open interactive vault secret prompt",
        }
    key_name = args.get("name", "")
    if not _valid_token(key_name, 128):
        return {"ok": False, "refused": True, "capability": "secrets.set", "reason": "refused: invalid secret key name"}

    vault_path = "vault/" + v["ai"] + "/" + v["account"]
    dialog_spec = {
        "kind": "AskCard",
        "masked": True,
        "text_align": "center",
        "paste_populates_without_closing": True,
        "enter_saves_immediately": True,
        "show_confirmation_message": False,
        "return_focus": "composer",
        "prefilled_key_name": key_name,
        "vault_path": vault_path,
        "session_id": v["session_id"],
    }

    if prompt_result == None:
        return {
            "ok": True,
            "capability": "secrets.set",
            "vault_path": vault_path,
            "key_name": key_name,
            "dialog": dialog_spec,
        }
    if type(prompt_result) != "dict":
        return {"ok": False, "refused": True, "capability": "secrets.set", "status": "refused: invalid prompt result"}

    # Shape host prompt result: NEVER echo or return secret_value under any outcome.
    outcome = prompt_result.get("outcome", "refused")
    if outcome == "cancelled":
        return {"ok": False, "refused": True, "capability": "secrets.set", "status": "cancelled"}
    if outcome == "stored":
        has_nonempty = bool(prompt_result.get("has_secret", False)) or (
            type(prompt_result.get("secret_value", "")) == "string" and len(prompt_result.get("secret_value", "")) > 0
        )
        if not has_nonempty:
            return {"ok": False, "refused": True, "capability": "secrets.set", "status": "refused: empty secret value"}
        if not bool(prompt_result.get("wrote_ok", True)):
            return {"ok": False, "refused": True, "capability": "secrets.set", "status": "refused: vault write failed"}
        return {"ok": True, "refused": False, "capability": "secrets.set", "status": "stored", "vault_path": vault_path, "key_name": key_name}

    why = prompt_result.get("reason", "")
    suffix = why if (type(why) == "string" and len(why) > 0) else "prompt refused"
    return {"ok": False, "refused": True, "capability": "secrets.set", "status": "refused: " + suffix}

def decide_session_open(caller, args):
    """R242: nexus_session_open(name, brief) visible secondary session with normalized short lowercase name, no focus steal, no auto-close."""
    v = validate_mcp_tool_call(caller, "nexus_session_open", args)
    if not v["ok"]:
        return v
    if bool(caller.get("is_child", False)):
        return {
            "ok": False,
            "refused": True,
            "capability": "session.open",
            "reason": "SEC REFUSED: child subagents cannot open secondary top-level sessions",
        }
    raw_name = args.get("name", "")
    norm_name = _ascii_lower_and_check_printable(raw_name)
    if norm_name == None or len(norm_name) == 0 or len(norm_name) > 64:
        return {
            "ok": False,
            "refused": True,
            "capability": "session.open",
            "reason": "refused: session name must be 1..64 printable ASCII characters",
        }
    brief = args.get("brief", "")
    if type(brief) != "string" or len(brief.strip()) == 0:
        return {
            "ok": False,
            "refused": True,
            "capability": "session.open",
            "reason": "refused: session brief must be non-empty",
        }

    return {
        "ok": True,
        "refused": False,
        "capability": "session.open",
        "ai": v["ai"],
        "account": v["account"],
        "parent_session_id": v["session_id"],
        "name": norm_name,
        "brief": brief,
        "visible_secondary": True,
        "focus_steal": False,
        "auto_close_on_turn_end": False,
    }

def test_mcp_contracts_r241_r242():
    caller = {"ai": "emma", "owner": "glenn", "account": "glenn", "session_id": "sess-1", "is_admin": True, "is_child": False}
    child = {"ai": "emma", "owner": "glenn", "account": "glenn", "session_id": "sess-2", "is_admin": True, "is_child": True}

    # R241: live masked AskCard dialog bound to vault/<ai>/<account>, returning only stored or cancelled/refused
    d_open = decide_secrets_set_prompt(caller, {"action": "set", "name": "ANTHROPIC_API_KEY"})
    if not d_open["ok"] or d_open["vault_path"] != "vault/emma/glenn" or not d_open["dialog"]["masked"] or d_open["dialog"]["show_confirmation_message"]:
        fail("R241 dialog contract mismatch")

    d_stored = decide_secrets_set_prompt(
        caller,
        {"action": "set", "name": "ANTHROPIC_API_KEY"},
        {"outcome": "stored", "secret_value": "SUPER_SECRET_DO_NOT_ECHO", "wrote_ok": True},
    )
    if not d_stored["ok"] or d_stored["status"] != "stored" or "SUPER_SECRET" in str(d_stored):
        fail("R241 stored response leaked secret or failed")

    d_cancel = decide_secrets_set_prompt(caller, {"action": "set", "name": "ANTHROPIC_API_KEY"}, {"outcome": "cancelled"})
    if d_cancel["ok"] or d_cancel["status"] != "cancelled":
        fail("R241 cancelled response mismatch")

    if decide_secrets_set_prompt(child, {"action": "set", "name": "ANTHROPIC_API_KEY"})["ok"]:
        fail("R241 must refuse child subagent")
    if decide_secrets_set_prompt(caller, {"action": "set", "name": "ANTHROPIC_API_KEY", "value": "leak"})["ok"]:
        fail("R241 must refuse raw secret in args")
    r_cap_raw = decide_secrets_set_prompt(caller, {"action": "set", "name": "ANTHROPIC_API_KEY", "Value": "leak"})
    if r_cap_raw["ok"] or r_cap_raw.get("capability") != "secrets.set":
        fail("R241 must refuse capitalized raw secret key with secrets.set capability")

    # R242: normalized short lowercase secondary session, never steals focus, never auto-closes
    s_ok = decide_session_open(caller, {"name": "  Hydrogen Pro  ", "brief": "Audit cold-path memory bounds"})
    if not s_ok["ok"] or s_ok["name"] != "hydrogen pro" or s_ok["focus_steal"] or s_ok["auto_close_on_turn_end"] or not s_ok["visible_secondary"]:
        fail("R242 session_open normalization or focus/auto_close invariant failed")

    if decide_session_open(child, {"name": "worker", "brief": "try"})["ok"]:
        fail("R242 must refuse child subagent")
    if decide_session_open(caller, {"name": "worker", "brief": "try", "focus_steal": True})["ok"]:
        fail("R242 must refuse spoofed focus_steal")
    if decide_session_open(caller, {"name": "   ", "brief": "try"})["ok"]:
        fail("R242 must refuse blank session name")
    if validate_mcp_tool_call(caller, "nexus_github", {"args": ["pr", "list"], "owner": "glenn"})["ok"]:
        fail("MCP validator must refuse spoofed caller owner key")
    if validate_mcp_tool_call(caller, "nexus_github", {"args": ["pr", "list"], "Owner": "glenn"}).get("capability") != "nexus_github.spoof":
        fail("MCP validator must refuse capitalized spoof key")
    if validate_mcp_tool_call({"ai": "emma", "owner": 123, "session_id": "s1"}, "nexus_github", {"args": ["pr", "list"]})["ok"]:
        fail("non-string caller owner must fail cleanly")
    if validate_mcp_tool_call({"ai": "a..b", "owner": "glenn", "session_id": "s1"}, "nexus_github", {"args": ["pr", "list"]})["ok"]:
        fail("dot-dot token in caller ai must fail")
    if validate_mcp_tool_call(caller, "nexus_ssh", {"action": "run", "host": "vision\nProxyCommand=evil", "command": "hostname"})["ok"]:
        fail("control char in host must fail")
    if validate_mcp_tool_call(caller, "nexus_github", {"args": [""]})["ok"]:
        fail("empty nexus_github args[0] must fail")
