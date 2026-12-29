"""Game Layer S4: MCP tool schemas, spoof/frame validation, and R241 nexus_secrets set prompt. nexus_session_open is not a tool."""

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

RAW_SECRET_ARG_KEYS = ["value", "secret", "secret_value", "plaintext", "password", "token"]

MCP_TOOL_SCHEMAS = {
    "nexus_secrets": {
        "required": ["action"],
        "props": {
            "action": {"type": "string", "enum": ["names", "init", "seat add", "seat list", "seat remove", "set", "grant", "exec"]},
            "name": {"type": "string", "min_len": 1, "max_len": 128},
            "seat": {"type": "string", "min_len": 1, "max_len": 64},
            "publicKey": {"type": "string", "min_len": 1, "max_len": 512},
            "names": {"type": "list_str"},
            "only": {"type": "list_str"},
            "command": {"type": "list_str"},
            "cwd": {"type": "string", "min_len": 1, "max_len": 1024},
            "timeoutSeconds": {"type": "int", "min": 1, "max": 3600},
        },
    },
    "nexus_ssh": {
        "required": ["action", "host"],
        "props": {
            "action": {"type": "string", "enum": ["run", "wait", "copy_to", "copy_from", "login"]},
            "host": {"type": "string", "min_len": 1, "max_len": 128},
            "command": {"type": "string", "min_len": 1, "max_len": 65536},
            "job": {"type": "string", "min_len": 1, "max_len": 128},
            "login": {"type": "string", "min_len": 1, "max_len": 32},
            "timeoutSeconds": {"type": "int", "min": 1, "max": 7200},
            "path": {"type": "string", "min_len": 1, "max_len": 1024},
            "remote": {"type": "string", "min_len": 1, "max_len": 1024},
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
            "id": {"type": "string", "min_len": 1, "max_len": 128},
            "what": {"type": "string", "min_len": 1, "max_len": 1024},
            "until": {"type": "string", "min_len": 1, "max_len": 128},
            "how_to_stop": {"type": "string", "min_len": 1, "max_len": 1024},
        },
    },
    "nexus_reserve": {
        "required": ["action"],
        "props": {
            "action": {"type": "string", "enum": ["acquire", "renew", "release"]},
            "slots": {"type": "int", "min": 1, "max": 1024},  # v1 tools/reserve: 1..1024, the host capacity's range
            "exclusive": {"type": "bool"},
            "minutes": {"type": "int", "min": 1, "max": 180},
            "waitSeconds": {"type": "int", "min": 0, "max": 600},
            "lease": {"type": "string", "min_len": 1, "max_len": 128},
        },
    },
    "nexus_bus_send": {
        "required": ["to", "subject", "body"],
        "props": {
            # v1.0.80 (tools.json nexus_bus_send, nexus_rpc/bus_tool.py:253): to is "nexus/" and 128 characters
            # at most, the subject 4096 characters (Python len: code points), the body 1 MiB of UTF-8 bytes,
            # and an empty body is a message.
            "to": {"type": "string", "min_len": 1, "max_chars": 134},
            "subject": {"type": "string", "min_len": 1, "max_chars": 4096},
            "body": {"type": "string", "max_bytes": 1048576},
            "reply_to": {"type": "string", "min_len": 1, "max_len": 128},
        },
    },
}

def _has_nul(s):
    return "\x00" in s

# What len counts on a string here: UTF-8 bytes or code points. Bounds below say which they mean.
_LEN_IS_BYTES = len("é") == 2
_ASCII = [chr(i) for i in range(128)]

def _chars(s):
    return len(list(s.codepoints())) if _LEN_IS_BYTES else len(s)

def _utf8_over(s, most):
    """Whether s is more than `most` bytes of UTF-8, without walking an ASCII-heavy string in Starlark."""
    if _LEN_IS_BYTES:
        return len(s) > most
    if len(s) > most:
        return True
    if len(s) * 4 <= most:
        return False
    rest = s
    for c in _ASCII:
        rest = rest.replace(c, "")
    ascii_n = len(s) - len(rest)
    if ascii_n + 2 * len(rest) > most:
        return True
    if ascii_n + 4 * len(rest) <= most:
        return False
    n = ascii_n
    for c in rest.codepoints():
        o = c if type(c) == "int" else ord(c)  # this runtime yields code points as ints
        n += 2 if o < 0x800 else (3 if o < 0x10000 else 4)
    return n > most

def _valid_token(tok, max_len = 64):
    if type(tok) != "string" or len(tok) == 0 or len(tok) > max_len or _has_nul(tok):
        return False
    allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-"
    if tok[0] == "." or tok[0] == "-":
        return False
    for i in range(len(tok)):
        if allowed.find(tok[i]) < 0:
            return False
    return True

def _valid_caller(caller):
    if type(caller) != "dict":
        return False, "", "", ""
    ai = caller.get("ai", "")
    owner = caller.get("owner", "")
    acct = caller.get("account", "") if caller.get("account", "") else owner
    sid = caller.get("session_id", "")
    if not _valid_token(ai, 64) or not _valid_token(acct.lower(), 64) or type(sid) != "string" or len(sid) == 0 or _has_nul(sid):
        return False, "", "", ""
    return True, ai, acct.lower(), sid

def validate_mcp_tool_call(caller, tool, args):
    """Validates MCP tool schema, additionalProperties:false, NUL guards, and caller-spoof prohibition."""
    ok_c, ai, acct, sid = _valid_caller(caller)
    if not ok_c:
        return {"ok": False, "refused": True, "reason": "MCP REFUSED: invalid server-bound caller context"}
    if type(tool) != "string" or tool not in MCP_TOOL_SCHEMAS:
        return {"ok": False, "refused": True, "reason": "MCP REFUSED: unknown tool '" + str(tool) + "'"}
    if type(args) != "dict":
        return {"ok": False, "refused": True, "reason": "MCP REFUSED: tool arguments must be a JSON object"}

    schema = MCP_TOOL_SCHEMAS[tool]
    props = schema["props"]

    for k in args.keys():
        if k in SPOOF_KEYS:
            return {
                "ok": False,
                "refused": True,
                "capability": tool + ".spoof",
                "reason": "SEC REFUSED: caller identity or session-control field '" + k + "' cannot appear in tool arguments",
            }
        if tool == "nexus_secrets" and args.get("action", "") == "set" and k in RAW_SECRET_ARG_KEYS:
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
            if "min_len" in spec and len(v) < spec["min_len"]:
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' shorter than minimum length"}
            if "max_len" in spec and len(v) > spec["max_len"]:
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' exceeds maximum length"}
            if "max_chars" in spec and _chars(v) > spec["max_chars"]:
                return {"ok": False, "refused": True, "reason": "MCP REFUSED: '" + k + "' exceeds maximum length"}
            if "max_bytes" in spec and _utf8_over(v, spec["max_bytes"]):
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

def test_mcp_contracts_r241():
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

    # Row 3.9: nexus_bus_send's sizes are v1's: subject 4096 characters, body 1 MiB of UTF-8 bytes, to
    # "nexus/" + 128 characters, and an empty body. Sizes, not whole 1 MiB strings, keep the suite fast.
    props = MCP_TOOL_SCHEMAS["nexus_bus_send"]["props"]
    if props["body"].get("max_bytes") != 1048576 or props["subject"].get("max_chars") != 4096 or props["to"].get("max_chars") != 134:
        fail("nexus_bus_send must carry v1's bounds: body 1048576 bytes, subject 4096 characters, to 134 characters")
    e = "é"
    if _utf8_over("b" * 8 + e, 10) or not _utf8_over("b" * 9 + e, 10):
        fail("body bytes: 'b' x 8 + é is 10 bytes (within 10), 'b' x 9 + é is 11 (over)")
    if _utf8_over(e * 5, 10) or not _utf8_over(e * 6, 10) or _utf8_over("b" * 10, 10) or not _utf8_over("b" * 11, 10):
        fail("body bytes: é counts 2 bytes, 'b' counts 1")
    if not validate_mcp_tool_call(caller, "nexus_bus_send", {"to": "nexus/" + "a" * 128, "subject": e * 4096, "body": ""})["ok"]:
        fail("a 4096-character subject of 2-byte characters (8192 bytes), the longest to and an empty body are v1's")
    if validate_mcp_tool_call(caller, "nexus_bus_send", {"to": "ada", "subject": e * 4097, "body": "b"})["ok"]:
        fail("a 4097-character subject must refuse")
    if validate_mcp_tool_call(caller, "nexus_bus_send", {"to": "a" * 135, "subject": "s", "body": "b"})["ok"]:
        fail("a 135-character to must refuse")

    # Row 3.9: a reserve request may name any slot count up to the host capacity's range (v1: 1..1024), not 64.
    if not validate_mcp_tool_call(caller, "nexus_reserve", {"action": "acquire", "slots": 200})["ok"]:
        fail("nexus_reserve must take 200 slots, past the old 64")
    if validate_mcp_tool_call(caller, "nexus_reserve", {"action": "acquire", "slots": 1025})["ok"]:
        fail("nexus_reserve slots stay within v1's 1..1024")

    # nexus_session_open is retired: absent from the schema, so the call is an unknown tool.
    retired = validate_mcp_tool_call(caller, "nexus_session_open", {"name": "hydrogen pro", "brief": "Audit cold-path memory bounds"})
    if retired["ok"] or "unknown tool" not in retired["reason"]:
        fail("nexus_session_open must be refused as an unknown tool")
    if validate_mcp_tool_call(caller, "nexus_github", {"args": ["pr", "list"], "owner": "glenn"})["ok"]:
        fail("MCP validator must refuse spoofed caller owner key")
