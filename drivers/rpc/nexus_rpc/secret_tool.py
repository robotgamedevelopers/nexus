"""nexus_ask_secret for every rpc harness: the AI asks the person, in the Nexus window's secret dialog, for a secret
for an account it is linked to (docs/secrets.md), as the Claude driver's AI does (drivers/claude/src/driver.ts
askSecret). The driver writes one ask-secret line and waits for the server's one secret line with its number; the
value never crosses the driver. models/RpcAskSecret.tla is this state machine: Asker.opened and closed are Open and
Close, ask is Ask, answer is Answer, and features is Features."""
import asyncio
import re

NAME = "nexus_ask_secret"
# Past the server's 10-minute dialog deadline (docs/secrets.md), so the server's timeout answers first.
TIMEOUT_SECONDS = 11 * 60
TOOL = {
    "name": NAME,
    "description": ("Ask the person, in the nexus window's secret dialog, to paste a secret for an account this AI is "
                    "linked to (for a claude account, what is \"oauth-token\"). Writes ask-secret and waits for the "
                    "person's answer, returning \"stored\" once the file is saved or \"refused: <reason>\" (\"no-client\", "
                    "\"busy\", \"cancelled\", \"timeout\" or \"malformed\"); the secret value never crosses this tool."),
    "inputSchema": {"type": "object", "required": ["account", "what", "why"], "additionalProperties": False,
                    "properties": {
                        "account": {"type": "string", "description": "The account name in accounts.json (1 to 64 "
                                                                     "letters, digits, -, _ or .)"},
                        "what": {"type": "string", "description": "The secret file the account's provider documents "
                                                                  "(for claude, \"oauth-token\")"},
                        "why": {"type": "string", "description": "One short line shown in the dialog saying why the "
                                                                 "secret is needed (at most 200 UTF-8 bytes)"}}},
}

# An account's name, and a secret file's: as drivers/claude/src/account.ts isAccountName (it reaches an argv).
NAME_RE = re.compile(r"[A-Za-z0-9_][A-Za-z0-9._-]{0,63}")
MAX_WHY = 200
MALFORMED_ACCOUNT = ("refused: malformed (account must be 1 to 64 letters, digits, -, _ or ., not starting with . "
                     "or -)")
MALFORMED_WHAT = ("refused: malformed (what must be a secret file name of 1 to 64 letters, digits, -, _ or ., not "
                  "starting with . or -)")
MALFORMED_WHY = ("refused: malformed (why must be one line of at most 200 UTF-8 bytes with no control, bidirectional "
                 "or zero-width characters)")


def is_name(value):
    return isinstance(value, str) and NAME_RE.fullmatch(value) is not None


def is_why(why):
    """As src/sync/secrets.cpp isSecretWhy (drivers/claude/src/protocol.ts): whole UTF-8 characters, at most 200 bytes,
    no control (C0, DEL or C1), bidirectional, zero-width or line/paragraph-separator characters."""
    if not isinstance(why, str):
        return False
    try:
        size = len(why.encode("utf-8"))
    except UnicodeEncodeError:  # a lone surrogate is not a whole character
        return False
    if size > MAX_WHY:
        return False
    for ch in why:
        cp = ord(ch)
        if (cp < 0x20 or 0x7f <= cp <= 0x9f or cp in (0x061c, 0x200e, 0x200f) or 0x202a <= cp <= 0x202e
                or 0x2066 <= cp <= 0x2069 or 0x200b <= cp <= 0x200d or cp in (0x2060, 0xfeff, 0x2028, 0x2029)):
            return False
    return True


def answer_of(msg):
    """The ask number and the tool's text for a server `secret` line (docs/driver-protocol.md), or ValueError."""
    ask, outcome, reason = msg.get("ask"), msg.get("outcome"), msg.get("reason")
    if type(ask) is not int or not 1 <= ask < 2**53:
        raise ValueError("Invalid secret answer number.")
    if reason is not None and (not isinstance(reason, str) or not reason):
        raise ValueError("Invalid secret answer reason.")
    if outcome == "stored":
        return ask, "stored"
    if outcome == "refused" and reason is not None:
        return ask, f"refused: {reason}"
    raise ValueError("Invalid secret answer outcome.")


def result(text):
    # As the Claude driver's tool: the answer is the text, a refusal among them, never a tool error.
    return {"content": [{"type": "text", "text": text}], "isError": False}


def served(turn):
    """The asker whose tool a turn serves (project_tools, backends.served_methods): the driver's, once its server's
    features line named "secrets", else None."""
    asker = getattr(turn, "asker", None)
    return asker if asker is not None and asker.secrets else None


class Asker:
    """The driver's asks, one driver process's: the server's feature, whether a turn is open, the numbers minted and
    the one ask open (models/RpcAskSecret.tla)."""

    def __init__(self, write):
        self.write = write          # writes one driver line: write(kind, **fields)
        self.secrets = False        # Features
        self.turn = False           # a turn open and not stopping
        self.asks = 0               # the last number minted
        self.asking = None          # (number, future) of the open ask

    def features(self, features):
        self.secrets = "secrets" in features

    def opened(self):
        self.turn = True

    def closed(self):
        """The turn ends, or the person stops it: the open ask resolves cancelled (Close)."""
        self.turn = False
        open_ask, self.asking = self.asking, None
        if open_ask and not open_ask[1].done():
            open_ask[1].set_result("refused: cancelled")

    def answer(self, msg):
        """The server's secret line: it resolves the open ask only when the numbers match (Answer)."""
        ask, text = answer_of(msg)
        if self.asking and self.asking[0] == ask:
            future = self.asking[1]
            self.asking = None
            if not future.done():
                future.set_result(text)

    async def ask(self, arguments):
        """The AI's nexus_ask_secret call: refused locally, never a line the server would refuse; else one
        ask-secret and its answer."""
        arguments = arguments if isinstance(arguments, dict) else {}
        account, what, why = arguments.get("account"), arguments.get("what"), arguments.get("why")
        if not is_name(account):
            return result(MALFORMED_ACCOUNT)
        if not is_name(what):
            return result(MALFORMED_WHAT)
        if not is_why(why):
            return result(MALFORMED_WHY)
        if not self.turn:
            return result("refused: cancelled")
        if not self.secrets:
            return result("refused: no-client")
        if self.asking is not None:
            return result("refused: busy")
        self.asks += 1
        future = asyncio.get_running_loop().create_future()
        self.asking = (self.asks, future)
        self.write("ask-secret", ask=self.asks, account=account, what=what, why=why)
        return result(await future)
