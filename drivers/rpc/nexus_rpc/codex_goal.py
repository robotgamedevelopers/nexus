"""Codex 0.167.2's thread-scoped goal operations, projected onto the Nexus goal line."""


def goal_request(prompt, sid):
    if prompt == "/goal":
        return "thread/goal/get", {"threadId": sid}
    if not prompt.startswith("/goal "):
        return None
    objective = prompt[len("/goal "):]
    if objective == "clear":
        return "thread/goal/clear", {"threadId": sid}
    return "thread/goal/set", {"threadId": sid, "objective": objective, "origin": "user", "status": "active"}


class CodexGoal:
    def __init__(self, sid, report):
        self.sid = sid
        self.report = report
        self.last = None
        self.revision = 0
        self.steer = None
        self.awaiting_start = False

    @property
    def active(self):
        return self.last is not None and self.last[0] == "active"

    def updated(self, goal):
        if goal is None:
            reading = ("cleared", "")
        elif (isinstance(goal, dict) and goal.get("threadId") == self.sid
              and isinstance(goal.get("objective"), str) and goal["objective"]
              and goal.get("status") in ("active", "paused", "blocked", "usageLimited", "budgetLimited", "complete")):
            reading = (goal["status"], goal["objective"])
        else:
            raise ValueError("Codex returned an invalid goal for this thread.")
        if reading != self.last:
            self.last = reading
            status, text = reading
            if status == "active":
                self.report("goal", state="set", text=text)
            elif status == "cleared":
                self.report("goal", state="cleared")
            else:
                self.report("goal", state="cleared", text=text, cause="Codex goal status: " + status)

    def notification(self, method, params):
        if params.get("threadId") != self.sid:
            return
        if method == "thread/goal/updated":
            self.updated(params["goal"])
            self.revision += 1
        elif method == "thread/goal/cleared":
            self.updated(None)
            self.revision += 1

    def answer(self, method, result, at_revision):
        # A notification received since this request was written gives newer root state. A late snapshot or
        # mutation reply still acknowledges its command but must not revive a completed or replaced goal.
        if at_revision != self.revision:
            return
        if method == "thread/goal/clear":
            if type(result.get("cleared")) is not bool:
                raise ValueError("Codex returned no goal-clear acknowledgement.")
            self.updated(None)   # false means the thread already had no goal
        else:
            goal = result["goal"]
            if method == "thread/goal/set" and goal is None:
                raise ValueError("Codex returned no goal for the set command.")
            self.updated(goal)
