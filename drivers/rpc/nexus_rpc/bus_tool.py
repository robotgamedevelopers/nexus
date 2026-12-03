"""Host-side MCP tool for the registry-selected AI. The provider receives only the receipt."""
import json
from pathlib import Path
import re
import subprocess
import sys

NAME = r"[A-Za-z0-9][A-Za-z0-9._-]{0,63}"
TOOL = "nexus_bus_send"
SCHEMA = {"type": "object", "properties": {
    "to": {"type": "string", "pattern": "^" + NAME + "$"},
    "subject": {"type": "string", "minLength": 1, "maxLength": 4096},
    "body": {"type": "string", "maxLength": 1048576},
    "reply_to": {"type": "string", "pattern": "^[0-9]+-[0-9]+$"}},
    "required": ["to", "subject", "body"], "additionalProperties": False}


BUS_ID = "[0-9]+-[0-9]+"   # a nova-bus message id, as the hook delivers it ("1796003830024-0")
# A native send's recipient: an AI of this Nexus by its name or as nexus/<name>, or an AI outside Nexus in the
# sending AI's bus roster (names through 128 bytes); the server decides which, and refuses any other.
NATIVE_TO = "^(?:nexus/)?[A-Za-z0-9][A-Za-z0-9._-]{0,127}$"
NATIVE_SCHEMA = {**SCHEMA, "properties": {**SCHEMA["properties"],
    "to": {"type": "string", "pattern": NATIVE_TO},
    "reply_to": {"type": "string", "pattern": "^(?:nx-[1-9][0-9]*-[0-9a-f]{32}|" + BUS_ID + ")$"}}}


def one_line(text):
    """Whether a subject is one line: no control character (C0, DEL, C1) and no line or paragraph separator, so that it
    never starts a line of the prompt it reaches an AI in (src/sync/bus_envelope.h; the server refuses any other)."""
    return not any(ord(c) < 0x20 or 0x7f <= ord(c) <= 0x9f or c in "  " for c in text)


def native_message(args):
    """Whether args are a native send the driver hands the server: a recipient as NATIVE_SCHEMA names one (an AI of this
    Nexus, also as nexus/<name>, or an AI outside Nexus, names through 128 bytes), a subject of one line through 4096
    bytes, a body, and a Nexus message id to reply to, if any (native_args has put a nova-bus id in the text). The
    server decides who the recipient is, and refuses any other."""
    if not isinstance(args, dict) or set(args) - {"to", "subject", "body", "reply_to"}:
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
ACTIONS = ["who", "pending", "show agents", "show codex-agents", "show codex-wake", "delivery", "status", "notify"]
KINDS = r"[a-z-]+(?:,[a-z-]+)*"
NATIVE_ID = r"nx-[1-9][0-9]*-[a-f0-9]{32}"
WHO_HELP = ("Action who lists every nexus AI, one line each: name, state (working, idle, down or configured), pips "
            "(the cells of its working strip: its turn plus each child agent or background program) and how long it "
            "has been in that state; then a line per child agent saying what it works on (the label its harness gave "
            "it, or unlabelled). Online AIs come first, then the offline ones with why (never started, driver down "
            "since, signed out, out of credits) and when each was last online; name live or offline gives one half. "
            "Then the AIs outside nexus your message bus roster names. Give name with who for one "
            "AI in full: also its goal, model and effort, account and credits left, the tool it runs, the messages "
            "waiting for it, its restarts today, what it says of itself, its seat and the messages you sent it with "
            "their stages. Lines are tab-separated. Action status sets what friends read of you: text (what you work "
            "on, one line) or taking (open or busy for new work, or clear for both). nexus also tells you of your friends "
            "without asking, at the start of your next turn: action notify shows which kinds you get, and notify with "
            "on or off (kinds, comma separated) turns them on or off: working, stopped, credits, credits-low, online, "
            "account, model, human, goal, compaction, ai-added, ai-removed, restart, delivery, wake-from-others.")
STATUS_TOOL = {"name":STATUS,"description":"See what your friends in nexus are doing, inspect delivery status for this "
               "conversation, or ask where a message you sent is (action delivery, with the id its send receipt gave): "
               "queued, delivered in a turn, or wake failed, with the time of each. " + WHO_HELP,
               "inputSchema":{"type":"object","properties":{"action":{"type":"string","enum":ACTIONS},
                                                             "id":{"type":"string","pattern":"^" + NATIVE_ID + "$"},
                                                             "name":{"type":"string","pattern":"^" + NAME + "$"},
                                                             "text":{"type":"string","pattern":"^[^\\r\\n\\t]{1,200}$"},
                                                             "taking":{"type":"string","enum":["open","busy","clear"]},
                                                             "on":{"type":"string","pattern":"^" + KINDS + "$","maxLength":256},
                                                             "off":{"type":"string","pattern":"^" + KINDS + "$","maxLength":256}},
                              "required":["action"],"additionalProperties":False}}


STATUS_REFUSAL = ("Invalid status query: action is one of " + ", ".join(ACTIONS) + "; delivery also takes id, the "
                  "nx-... id its send receipt gave, and the others take nothing else.")


def status_action(args):
    """The status query's action line, or None for an invalid query: delivery takes the id of a sent message, and who
    may take the name of one AI."""
    if not isinstance(args, dict) or args.get("action") not in ACTIONS:
        return None
    if args["action"] == "delivery":
        if set(args) != {"action", "id"} or not isinstance(args["id"], str) or not re.fullmatch(NATIVE_ID, args["id"]):
            return None
        return "delivery " + args["id"]
    if args["action"] == "status":
        if set(args) == {"action", "text"} and isinstance(args["text"], str) and re.fullmatch(r"[^\r\n\t]{1,200}", args["text"]):
            return "status text " + args["text"]
        if set(args) == {"action", "taking"} and args["taking"] in ("open", "busy", "clear"):
            return "status " + args["taking"]
        return None
    if args["action"] == "notify" and len(args) == 2:
        (key, value), = ((k, v) for k, v in args.items() if k != "action")
        ok = key in ("on", "off") and isinstance(value, str) and len(value) <= 256 and re.fullmatch(KINDS, value)
        return f"notify {key} {value}" if ok else None
    if args["action"] == "who" and set(args) == {"action", "name"}:
        return "who " + args["name"] if isinstance(args["name"], str) and re.fullmatch(NAME, args["name"]) else None
    return args["action"] if set(args) == {"action"} else None

NATIVE_TOOL = {"name": TOOL, "description": "Send to another AI: an AI of this nexus by its name (or nexus/<name>), or an "
               "AI outside nexus in your message bus roster; nexus_bus_status who lists them. To reply in the original "
               "chat, include its message ID. A turn another AI's message opens is peer talk: the person sees it "
               "folded into one quiet line, so answer that AI with this tool, and you may end the turn with no text at "
               "all. To ask the person something from it, end the turn with the question.",
               "inputSchema": NATIVE_SCHEMA}


def validate(grant):
    ai, _, endpoint = grant.partition("@")
    if not re.fullmatch(NAME, ai) or not re.fullmatch(r"127\.0\.0\.1:[1-9][0-9]{0,4}", endpoint) or int(endpoint.split(":")[1]) > 65535:
        raise ValueError("Invalid bus grant")
    return ai, endpoint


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
        input=body + "\n", text=True, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, cwd=home, timeout=15,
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
        return {"tools": [{"name": TOOL, "description": "Send a message or reply as yourself to an AI.", "inputSchema": SCHEMA}]}
    if method == "tools/call" and params.get("name") == TOOL:
        try:
            return {"content": [{"type": "text", "text": send(grant, params.get("arguments"))}]}
        except (ValueError, OSError, subprocess.SubprocessError):
            return {"isError": True, "content": [{"type": "text", "text": "Send returned no receipt. Check the recipient and bus connection."}]}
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
