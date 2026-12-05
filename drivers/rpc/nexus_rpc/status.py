"""The status vocabulary every driver speaks (docs/driver-protocol.md `status`; src/driver/status.h): what the AI is
doing now, in Rex's words (Glenn, 2026-12-05: "Let's learn what we can from rex and incorporate its good ideas"). The
driver says it from the lines it already writes, so the server reads one typed state for Codex, Antigravity, Grok and
Muse as for Claude: a turn that opens is working; one that ends well is done, stopped is idle; an error is blocked, on
auth (no login it can use), credits (a usage or model limit, with the reset time the harness named) or an error in the
harness's own words (its cause, as `refused` and `grok_refused` give it), never a cause the driver made up. The same
rules as drivers/claude/src/status.ts; tests/driver/status_cases.json holds both to them. Written only to a server whose
`server` line named "status". Pure."""
import json
import re

MAX_MSG = 400   # kMaxStatusMsg, in bytes

_BREAKS = re.compile("[\u0000-\u001f\u007f-\u009f\u2028\u2029]+")


def blocked_on(code):
    """What an error of `code` blocks on; None for a notice or a protocol refusal, which block nothing."""
    if code == "no-credential":
        return "auth"
    if code in ("usage-limit", "model-limit"):
        return "credits"
    if code in ("protocol", "session-not-found"):
        return None
    return "error"


def one_line(text):
    """`text` as one line of at most MAX_MSG bytes, cut between characters."""
    line = _BREAKS.sub(" ", str(text or "")).strip()
    while len(line.encode()) > MAX_MSG:
        line = line[:-1]
    return line


class StatusVoice:
    def __init__(self):
        self._said = None
        self._said_state = None
        self._pending = None    # the open turn's error, said at its done
        self._open = False

    def opened(self):
        """A turn opened: working."""
        self._open = True
        self._pending = None
        return self._say({"kind": "status", "state": "working"})

    def wrote(self, m):
        """The driver wrote `m`: the status lines to write after it, if its state changed."""
        kind = m.get("kind")
        if kind == "error":
            on = blocked_on(m.get("code"))
            if on is None:
                return []
            line = {"kind": "status", "state": "blocked", "blocked_on": on}
            msg = one_line(m.get("cause", ""))
            if msg:
                line["msg"] = msg
            if on == "credits" and m.get("resets_at") is not None:
                line["resets_at"] = m["resets_at"]
            if m.get("turn") is not None and self._open:
                self._pending = line
                return []
            return self._say(line)
        if kind == "done":
            self._open = False
            pending, self._pending = self._pending, None
            if m.get("outcome") == "ok":
                return self._say({"kind": "status", "state": "done"})
            if m.get("outcome") == "stopped":
                return self._say({"kind": "status", "state": "idle"})
            return self._say(pending or {"kind": "status", "state": "blocked", "blocked_on": "error"})
        if kind == "busy":
            if self._open:
                return []
            if m.get("busy"):
                return self._say({"kind": "status", "state": "working"})
            # The harness's own work ended: idle, unless what it said before (done, blocked) still stands.
            return self._say({"kind": "status", "state": "idle"}) if self._said_state == "working" else []
        return []

    def _say(self, line):
        text = json.dumps(line, sort_keys=True)
        if text == self._said:
            return []
        self._said = text
        self._said_state = line["state"]
        return [line]
