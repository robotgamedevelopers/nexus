"""Host-side MCP tool for the registry-selected AI. The provider receives only the receipt."""
from . import served
import json
from pathlib import Path
import re
import subprocess
import sys

NAME = r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}"
TOOL = "nexus_bus_send"
SCHEMA = served.tool("nexus_bus_send.peer")["inputSchema"]


BUS_ID = "[0-9]+-[0-9]+"   # a nova-bus message id, as the hook delivers it ("1796003830024-0")
# A native send's recipient: an AI of this Nexus by its name or as nexus/<name>, or an AI outside Nexus in the
# sending AI's bus roster (names through 128 bytes); the server decides which, and refuses any other.
NATIVE_TO = r"^(?:(?:nexus/)?[A-Za-z0-9][A-Za-z0-9._-]{0,127}|nexus-[A-Za-z0-9][A-Za-z0-9._-]{0,63}-\*)$"
# A timed message (docs/notes.md): at, a UTC time, or in, a duration; the server holds it and delivers it then. A timer
# (docs/notes.md, "Timers"): every, a duration in the grammar of in, with a key; the server checks its range (5m to 30d).
AT = r"[0-9]{4}-[0-9]{2}-[0-9]{2}[T ][0-9]{2}:[0-9]{2}(?::[0-9]{2})?Z"
IN = r"(?:[0-9]{1,7}[smhd])+"
KEY = r"[a-z0-9][a-z0-9-]{0,63}"   # a wake's key: one pending per author and key
NATIVE_SCHEMA = served.tool("nexus_bus_send")["inputSchema"]


def one_line(text):
    """Whether a subject is one line: no control character (C0, DEL, C1) and no line or paragraph separator, so that it
    never starts a line of the prompt it reaches an AI in (src/sync/bus_envelope.h; the server refuses any other)."""
    return not any(ord(c) < 0x20 or 0x7f <= ord(c) <= 0x9f or c in "  " for c in text)


TIMER_NEEDS_KEY = ("A timer needs a key (a slug, such as daily-review), so that setting it again replaces it rather "
                   "than stacking a second one.")
NO_REPEAT = "This nexus server does not repeat timed messages (every): update nexus."


def native_message(args):
    """Whether args are a native send the driver hands the server: a recipient as NATIVE_SCHEMA names one (an AI of this
    Nexus, also as nexus/<name>, or an AI outside Nexus, names through 128 bytes), a subject of one line through 4096
    bytes, a body, and a Nexus message id to reply to, if any (native_args has put a nova-bus id in the text). The
    server decides who the recipient is, and refuses any other."""
    if not isinstance(args, dict) or set(args) - {"to", "subject", "body", "reply_to", "at", "in", "key", "every"}:
        return False
    if "at" in args and "in" in args:
        return False
    if "at" in args and not (isinstance(args["at"], str) and re.fullmatch(AT, args["at"])):
        return False
    if "in" in args and not (isinstance(args["in"], str) and re.fullmatch(IN, args["in"])):
        return False
    if "every" in args and ("key" not in args or not (isinstance(args["every"], str) and re.fullmatch(IN, args["every"]))):
        return False
    if "key" in args and ("at" not in args and "in" not in args and "every" not in args or
                          not (isinstance(args["key"], str) and re.fullmatch(KEY, args["key"]))):
        return False
    to, subject, body, reply = args.get("to"), args.get("subject"), args.get("body"), args.get("reply_to", "")
    return (isinstance(to, str) and re.fullmatch(NATIVE_TO, to) is not None and isinstance(body, str) and
            isinstance(subject, str) and bool(subject.strip()) and len(subject.encode()) <= 4096 and
            one_line(subject) and isinstance(reply, str) and
            ("reply_to" not in args or re.fullmatch(r"nx-[1-9][0-9]*-[a-f0-9]{32}", reply) is not None))


def bus_reply(args):
    """True when the reply answers a message that came over the nova-bus, not a nexus-native one."""
    return isinstance(args, dict) and isinstance(args.get("reply_to"), str) and re.fullmatch(BUS_ID, args["reply_to"]) is not None


def native_args(args):
    """A nova-bus reply sent where no nova-bus sender is granted: nexus delivery, the id kept in the text."""
    if not bus_reply(args):
        return args
    rest = {k: v for k, v in args.items() if k != "reply_to"}
    if isinstance(rest.get("body"), str):
        rest["body"] = "In reply to message bus id " + args["reply_to"] + "\n\n" + rest["body"]
    return rest
STATUS = "nexus_bus_status"
NOTES_ACTIONS = ["scheduled", "cancel", "board", "board all", "board post", "board read", "board save", "board take"]
ACTIONS = ["show sessions", "who", "pending", "show agents", "show codex-agents", "show codex-wake", "delivery", "status",
           "notify", "start", "restart", "name"] + NOTES_ACTIONS
KINDS = r"[a-z-]+(?:,[a-z-]+)*"
NATIVE_ID = r"nx-[1-9][0-9]*-[a-f0-9]{32}"
NOTES_ID = r"n[wb]-(?:[0-9a-f]{16}-)?[1-9][0-9]{0,18}"
WITH_ID = {"cancel", "board read", "board save", "board take"}
STATUS_TOOL = served.tool("nexus_bus_status")


STATUS_REFUSAL = ("Invalid status query: action is one of " + ", ".join(ACTIONS) + "; delivery also takes id, the "
                  "nx-... id its send receipt gave; who may take a name; start takes the name of the AI to start; name takes text; status takes "
                  "text, taking or both; notify may take "
                  "on or off; cancel, board read, board save and board take take the id scheduled or board lists; board "
                  "post takes text, and to and attach if given; board save also a name if given; the others take "
                  "nothing else.")


# tools.json's nexus_bus_status text maxLength.
STATUS_TEXT_LIMIT = 65536
# A status query refused: what the status action takes, said plainly rather than the whole list of actions.
STATUS_SET_REFUSAL = ("Give the status action text (what you work on: any words, punctuation included; friends "
                      "read its first 200 bytes as one line), taking (open, busy or clear), or both, and nothing else.")


def refusal(args):
    """What an invalid status query is told: for the status action, what it takes; else the whole list."""
    return STATUS_SET_REFUSAL if isinstance(args, dict) and args.get("action") == "status" else STATUS_REFUSAL


def status_line(args):
    """The query line of an action other than the notes verbs, or None for an invalid one: delivery takes the id of a
    sent message, who may take the name of one AI, start takes it, status its text, taking or both, and notify on or
    off."""
    if args["action"] == "show sessions":
        name, after = args.get("name"), args.get("after", "0")
        if set(args) - {"action", "name", "after"} or (name is not None and not
                (isinstance(name, str) and re.fullmatch(NAME, name))):
            return None
        if not isinstance(after, str) or not re.fullmatch(r"[0-9]{1,20}", after):
            return None
        return f"show sessions {name or '*'} {after}"
    if "after" in args:
        return None
    if args["action"] == "delivery":
        if set(args) != {"action", "id"} or not isinstance(args["id"], str) or not re.fullmatch(NATIVE_ID, args["id"]):
            return None
        return "delivery " + args["id"]
    if args["action"] == "name":
        # The session's own name, as the session menu shows it (docs/merge.md): nexus keeps it lowercase.
        text = args.get("text")
        if set(args) != {"action", "text"} or not isinstance(text, str) or not text.strip() or len(text) > 1024:
            return None
        return "name " + text
    if args["action"] == "status":
        # Any words, punctuation and all, as the schema allows (STATUS_TEXT_LIMIT); the server keeps the first 200
        # bytes as one line and its answer says when it cut (Hub::busStatus; Johnny, 2026-12-05).
        # Text, taking or both in one call (rough edge 14), each checked as it is alone; both go as
        # "status <taking> text <words>".
        if not set(args) - {"action"} or set(args) - {"action", "text", "taking"}:
            return None
        if "text" in args and not (isinstance(args["text"], str) and args["text"].strip()
                                   and len(args["text"]) <= STATUS_TEXT_LIMIT):
            return None
        if "taking" in args and args["taking"] not in ("open", "busy", "clear"):
            return None
        if "text" not in args:
            return "status " + args["taking"]
        return "status " + (args["taking"] + " " if "taking" in args else "") + "text " + args["text"]
    if args["action"] == "notify" and len(args) == 2:
        (key, value), = ((k, v) for k, v in args.items() if k != "action")
        ok = key in ("on", "off") and isinstance(value, str) and len(value) <= 256 and re.fullmatch(KINDS, value)
        return f"notify {key} {value}" if ok else None
    if args["action"] in ("who", "start", "restart") and set(args) == {"action", "name"}:
        ok = isinstance(args["name"], str) and re.fullmatch(NAME, args["name"])
        return args["action"] + " " + args["name"] if ok else None
    if args["action"] in ("start", "restart"):
        return None
    return args["action"] if set(args) == {"action"} else None


def status_query(args):
    """The status query as the server takes it (its action, and the notes verbs' arguments), or None for an invalid
    one. The actions before the notes are one line (status_line: "delivery <id>", "who <name>", "status text ..."); a
    notes verb carries its arguments: cancel and the board's read, save and take an id as scheduled or board lists it;
    board post its text, and to and attach if given; board save a name if given."""
    if not isinstance(args, dict) or args.get("action") not in ACTIONS:
        return None
    action = args["action"]
    if action not in NOTES_ACTIONS:
        line = status_line(args)
        return None if line is None else {"action": line}
    allowed = {"action"} | ({"id"} if action in WITH_ID else set()) | \
        ({"text", "to", "attach"} if action == "board post" else set()) | ({"name"} if action == "board save" else set())
    if set(args) - allowed or (action in WITH_ID) != ("id" in args) or (action == "board post") != ("text" in args):
        return None
    if "id" in args and not (isinstance(args["id"], str) and re.fullmatch(NOTES_ID, args["id"])):
        return None
    if "text" in args and not (isinstance(args["text"], str) and args["text"].strip()):
        return None
    if "to" in args and not (isinstance(args["to"], str) and re.fullmatch("(?:nexus/)?" + NAME, args["to"])):
        return None
    if "attach" in args and not (isinstance(args["attach"], list) and len(args["attach"]) <= 20 and
                                 all(isinstance(p, str) and p for p in args["attach"])):
        return None
    if "name" in args and not (isinstance(args["name"], str) and args["name"] and "/" not in args["name"]):
        return None
    return dict(args)


def status_action(args):
    """The status query's action line (status_query's action), or None for an invalid query."""
    query = status_query(args)
    return None if query is None else query["action"]

NATIVE_TOOL = served.tool("nexus_bus_send")

# The AI's ledger and presence (docs/coming-back.md): one `ledger` line to the server, answered by bus-result.
OWN = "nexus_own"
DUTY = "nexus_duty"
UNTIL = r"\+[1-9][0-9]{0,5}[mh]|[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z"
OWN_ID = r"(?:own|ended-work)-[1-9][0-9]*"   # a declaration, or a notice of ended work (both as list shows them)
OWN_TOOL = served.tool(OWN)
DUTY_TOOL = served.tool(DUTY)


def ledger_args(name, args):
    """The fields of the ledger line for a call of nexus_own or nexus_duty, or None for a call that is not one."""
    if not isinstance(args, dict) or not all(isinstance(v, str) for v in args.values()):
        return None
    if "until" in args and not re.fullmatch(UNTIL, args["until"]):
        return None
    if name == OWN:
        action = args.get("action")
        if set(args) - {"action", "id", "what", "until", "how_to_stop"} or action not in ("declare", "release", "list"):
            return None
        if (action == "declare") != ("what" in args) or (action == "release") != ("id" in args):
            return None
        if "id" in args and not re.fullmatch(OWN_ID, args["id"]):
            return None
        if action != "declare" and ("until" in args or "how_to_stop" in args):
            return None
        return dict(args)
    if name == DUTY:
        if set(args) - {"state", "until", "note"} or args.get("state", "on") not in ("on", "available", "off"):
            return None
        if "state" not in args and args:
            return None
        return {"action": "duty", **args}
    return None


def validate(grant):
    ai, _, endpoint = grant.partition("@")
    if not re.fullmatch(NAME, ai) or not re.fullmatch(r"127\.0\.0\.1:[1-9][0-9]{0,4}", endpoint) or int(endpoint.split(":")[1]) > 65535:
        raise ValueError("Invalid bus grant")
    return ai, endpoint


def _bus_error_words(stderr):
    """First sanitized nova-bus/nova-secrets/SEND FAILED diagnostic line, without passing arbitrary secrets."""
    if not stderr:
        return ""
    for raw in stderr.splitlines():
        if not raw.startswith(("nova-bus", "nova-secrets", "SEND FAILED")):
            continue
        line = "".join(" " if (ord(c) < 0x20 or ord(c) == 0x7f) else c for c in raw)[:200].strip()
        if line:
            return line
    return ""


def send(grant, args):
    ai, endpoint = validate(grant)
    if not isinstance(args, dict) or set(args) - SCHEMA["properties"].keys():
        raise ValueError("Invalid arguments")
    to, subject, body = (args.get(k) for k in ("to", "subject", "body"))
    if not isinstance(to, str) or not re.fullmatch(NAME, to) or not isinstance(subject, str) or not 0 < len(subject) <= 4096 or not one_line(subject) or not isinstance(body, str) or len(body.encode()) > 1048576:
        raise ValueError("Invalid message")
    reply = args.get("reply_to")
    if reply is not None and (not isinstance(reply, str) or not re.fullmatch("[0-9]+-[0-9]+", reply)):
        raise ValueError("Invalid reply ID")
    home = Path.home()
    bin_dir = home / ".local/bin"
    result = subprocess.run([bin_dir / "nova-secrets", "exec", "--only", "NOVA_BUS_PASSWORD", "--",
        bin_dir / "nova-bus", "send", "--as", ai, "--to", to, *(["--re", reply] if reply else []), "--", subject, "-"],
        input=body + "\n", text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=home, timeout=15,
        env={"HOME": str(home), "PATH": "/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin", "NOVA_BUS_USER": "bus", "NOVA_BUS_REDIS": endpoint},
        check=True)
    return result.stdout.strip()


def respond(grant, msg):
    method = msg.get("method")
    params = msg.get("params", {})
    if method == "initialize":
        return {"protocolVersion": params["protocolVersion"], "capabilities": {"tools": {}}, "serverInfo": {"name": "nexus", "version": "1"}}
    if method == "ping":
        return {}
    if method == "tools/list":
        return {"tools": [served.tool("nexus_bus_send.peer")]}
    if method == "tools/call" and params.get("name") == TOOL:
        try:
            return {"content": [{"type": "text", "text": send(grant, params.get("arguments"))}]}
        except ValueError as error:
            return {"isError": True, "content": [{"type": "text", "text": f"Invalid bus send: {error}."}]}
        except subprocess.TimeoutExpired:
            return {"isError": True, "content": [{"type": "text", "text": "Bus send timed out waiting for nova-bus (transient delay). Send it again shortly."}]}
        except subprocess.CalledProcessError as error:
            words = _bus_error_words(error.stderr)
            detail = words if words else f"nova-bus send exited {error.returncode} (transient failure)"
            return {"isError": True, "content": [{"type": "text", "text": f"Bus send failed: {detail}. Send it again shortly."}]}
        except OSError as error:
            detail = error.strerror or type(error).__name__
            return {"isError": True, "content": [{"type": "text", "text": f"Bus send could not start ({detail}). Send it again shortly."}]}
    raise ValueError("Unknown method")


if __name__ == "__main__":
    grant = sys.argv[1]
    validate(grant)
    for line in sys.stdin:
        msg = json.loads(line)
        if "id" not in msg:
            continue
        response = {"id": msg["id"], "jsonrpc": "2.0"}
        try:
            response["result"] = respond(grant, msg)
        except (KeyError, ValueError, TypeError):
            response["error"] = {"code": -32601, "message": "Unsupported request"}
        print(json.dumps(response), flush=True)
