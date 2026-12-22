#!/usr/bin/env python3
"""Write cases.json, the v1 record of nexus_secrets exec. Do not put v2 differences here."""
import json
from pathlib import Path

STORE = "/var/empty/nova-secrets"
GRANTS = "/var/empty/nexus"
HOLDER = "/opt/nexus-tools-real/holder"

def refusal_exec(ai):
    line = ai + " secrets.exec"
    how = 'adding the line "%s" to %s/tool-grants' % (line, GRANTS)
    way = ("the person, or the AI marked admin in ais.json, grants it by " + how +
           "; ask for it with nexus_bus_send to the admin AI, or ask the person in your tab, naming secrets.exec and what you need it for")
    return "requires the secrets.exec capability, which %s does not hold; %s" % (ai, way)

def no_name(ai, names):
    # tools/secrets/main.go deny no-name, printed as SECRETS EXEC REFUSED reason=no-name.
    joined = ", ".join(names)
    return ("SECRETS EXEC REFUSED reason=no-name: unknown secret name(s) %s: %s/%s.yaml holds no such name; "
            "run: nova-secrets names --store %s --as %s") % (joined, STORE, ai, STORE, ai)

TIMEOUT = "timeoutSeconds is a whole number of seconds, 1 or more (any length you want; there is no upper limit)"

def caller(ai, admin):
    return {"ai": ai, "admin": admin, "account": ai}

def exec_args(**extra):
    args = {"action": "exec", "command": [HOLDER], "only": ["API_KEY"]}
    args.update(extra)
    return args

cases = [
    {
        "name": "admin exec injects a secret the vault holds",
        "caller": caller("marlow", True),
        "args": exec_args(timeoutSeconds=120),
        "vault": {"API_KEY": "top-secret-demo-val"},
        "grants": [],
        "expect": {
            "is_error": False,
            "spawned": True,
            "timeout_seconds": 120,
            "env": {"API_KEY": "top-secret-demo-val"},
            "text_has": "SECRETS EXEC EXIT 0",
        },
    },
    {
        "name": "admin exec of a name the vault does not hold",
        "caller": caller("marlow", True),
        "args": exec_args(only=["NOPE"]),
        "vault": {},
        "grants": [],
        "expect": {
            "is_error": True,
            "spawned": False,
            "text": no_name("marlow", ["NOPE"]),
        },
    },
    {
        "name": "non-admin with a secrets.exec grant",
        "caller": caller("quill", False),
        "args": exec_args(),
        "vault": {"API_KEY": "top-secret-demo-val"},
        "grants": ["secrets.exec"],
        "expect": {
            "is_error": False,
            "spawned": True,
            "timeout_seconds": 120,
            "env": {"API_KEY": "top-secret-demo-val"},
            "text_has": "SECRETS EXEC EXIT 0",
        },
    },
    {
        "name": "non-admin with only secrets.exec-name.API_KEY",
        "caller": caller("quill", False),
        "args": exec_args(),
        "vault": {"API_KEY": "top-secret-demo-val"},
        "grants": ["secrets.exec-name.API_KEY"],
        "expect": {
            "is_error": False,
            "spawned": True,
            "timeout_seconds": 120,
            "env": {"API_KEY": "top-secret-demo-val"},
            "text_has": "SECRETS EXEC EXIT 0",
        },
    },
    {
        "name": "non-admin with no grant",
        "caller": caller("quill", False),
        "args": exec_args(),
        "vault": {"API_KEY": "top-secret-demo-val"},
        "grants": [],
        "expect": {
            "is_error": True,
            "spawned": False,
            "text": refusal_exec("quill"),
        },
    },
    {
        "name": "admin timeout of 7200 seconds",
        "caller": caller("marlow", True),
        "args": exec_args(timeoutSeconds=7200),
        "vault": {"API_KEY": "top-secret-demo-val"},
        "grants": [],
        "expect": {
            "is_error": False,
            "spawned": True,
            "timeout_seconds": 7200,
            "env": {"API_KEY": "top-secret-demo-val"},
        },
    },
    {
        "name": "admin timeout of 0",
        "caller": caller("marlow", True),
        "args": exec_args(timeoutSeconds=0),
        "vault": {"API_KEY": "top-secret-demo-val"},
        "grants": [],
        "expect": {"is_error": True, "spawned": False, "text": TIMEOUT},
    },
    {
        "name": "admin timeout that is not an integer",
        "caller": caller("marlow", True),
        "args": exec_args(timeoutSeconds="soon"),
        "vault": {"API_KEY": "top-secret-demo-val"},
        "grants": [],
        "expect": {"is_error": True, "spawned": False, "text": TIMEOUT},
    },
    {
        "name": "request field ai is not the caller",
        "via": "mcp",
        "caller": caller("quill", False),
        "args": exec_args(ai="marlow"),
        "vault": {"API_KEY": "top-secret-demo-val"},
        "grants": [],
        "expect": {"is_error": True, "spawned": False, "text": "invalid vault arguments"},
    },
]

out = Path(__file__).with_name("cases.json")
out.write_text(json.dumps({
    "about": "v1 record of nexus_secrets exec, written by gen_cases.py. Deliberate v2 differences belong in overrides.json.",
    "cases": cases,
}, indent=1) + "\n")
print("wrote", out, "cases", len(cases))
