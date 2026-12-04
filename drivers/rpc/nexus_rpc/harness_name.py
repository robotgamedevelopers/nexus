"""The harness's own name for its session, as the driver's `name` line (docs/driver-protocol.md; AGENTS.md "Sessions").

Each harness says it in its own words, for its own session only (a sub-agent's thread or session is not the AI's):

- Codex: the thread's `name` in thread/start's and thread/resume's answer (null: none yet), and the notification
  thread/name/updated (threadId, threadName; no threadName: the name was cleared), which Codex sends for the name it
  gives a thread and for thread/name/set (`codex app-server generate-ts`, 0.153.4: Thread.name,
  ThreadNameUpdatedNotification).
- Muse: session/nameChanged (sessionId, name, nameOrigin "automatic" or the person's; fixtures/muse-1.4.25-*.json).
- Grok and Antigravity: ACP's session/update session_info_update with `title` (null: cleared; absent: unchanged)
  (fixtures/grok-1.0.88-subagent-after-turn.json, fixtures/antigravity-1.5.16-subagent-spawn.json).

The line is written when the name differs from the last this process wrote: a host kept across turns, or a new one,
says a name the server already holds only once (the server keeps it across restarts, so saying it again changes
nothing). models/HarnessName.tla is the Claude driver's reader of the same rule; here the harness gives the name whole,
so there is no reading in pieces to model.
"""


def name_of(harness, sid, method, params):
    """The name a harness message says for session `sid`: a string ("" for none), or None when it says nothing of it."""
    if not isinstance(params, dict) or sid is None:
        return None
    if harness == "codex" and method == "thread/name/updated" and params.get("threadId") == sid:
        name = params.get("threadName")
        return name if isinstance(name, str) else ""
    if harness == "muse" and method == "session/nameChanged" and params.get("sessionId") == sid:
        name = params.get("name")
        return name if isinstance(name, str) else ""
    if harness in ("grok", "antigravity") and method == "session/update" and params.get("sessionId") == sid:
        update = params.get("update")
        if isinstance(update, dict) and update.get("sessionUpdate") == "session_info_update" and "title" in update:
            title = update.get("title")
            return title if isinstance(title, str) else ""
    return None


class HarnessName:
    """The driver's name line for one process: what it last said, and the session it follows."""

    def __init__(self, harness, emit):
        self.harness = harness
        self.emit = emit
        self.sid = None
        self.said = None

    def session(self, sid):
        """The harness's session (the driver's session line): only its names are taken."""
        self.sid = sid

    def say(self, name):
        name = " ".join(name.split()) if isinstance(name, str) else ""
        if name != self.said:
            self.said = name
            self.emit("name", text=name)

    def thread(self, thread):
        """Codex's thread, as thread/start or thread/resume answered it: its name, when it has one."""
        if isinstance(thread, dict) and isinstance(thread.get("name"), str) and thread["name"].strip():
            self.say(thread["name"])

    def notification(self, method, params):
        name = name_of(self.harness, self.sid, method, params)
        if name is not None:
            self.say(name)
