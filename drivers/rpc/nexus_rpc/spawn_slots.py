"""A Muse AI's sub-agent slots: who holds them, a refused spawn's readout, and the line that says one is free
(models/SpawnSlots.tla).

Muse 1.4.25 holds one of the root's execution slots (agents.execution_capacity, 8 with the root's own unless
configured) for every sub-agent whose control status is not resultReady or closed, and refuses a spawn with
root_capacity_exhausted while they are all held. Its refusal names neither the holders nor when one frees, so an AI
refused all evening of 2026-11-30 could only try again and again. What this module does:
- it keeps the holders from the session's `subagent` items (their id, path or role, objective and status);
- a refused spawn of the root is answered at once with a readout (used, limit, and who holds them), steered into the
  running turn (backends.muse_slots);
- once a holder ends after a refusal, the AI is told a slot is free: in the running turn when there is one and it
  takes the line, else at the start of its next turn (backends.muse_prompt, the wake's prompt in muse_idle);
- nexus_health shows the same readout (driver.Turn.health).

Nothing here does I/O; the caller writes what it returns.
"""

import json
import re

# Muse's default agents.execution_capacity: the root's own slot and seven sub-agents.
MUSE_SLOTS = 8
# The control statuses that end a sub-agent and free its slot (backends.MUSE_ENDED).
ENDED = {"resultReady", "closed"}
REFUSAL = "root_capacity_exhausted"
FREE = ("A sub-agent slot is free now (one ended since Muse refused your spawn with root_capacity_exhausted): "
        "you can spawn again.")


def _numbers(value, out):
    """occupied and limit, wherever a refusal's output carries them (Muse's CapacitySnapshotV1)."""
    if isinstance(value, dict):
        for key in ("occupied", "limit"):
            if type(value.get(key)) is int and key not in out:
                out[key] = value[key]
        for v in value.values():
            _numbers(v, out)
    elif isinstance(value, list):
        for v in value:
            _numbers(v, out)
    elif isinstance(value, str) and value[:1] in "{[":
        try:
            _numbers(json.loads(value), out)
        except ValueError:
            pass
    return out


# How many holders a readout names; the rest are counted.
SHOWN = 16

# Muse's failure of a spawn it admitted and could not start, when its sub-agent id counter went back with a session
# resumed from an older checkpoint and the reused id collides with an owner Muse still holds (Aurora, 2026-12-21: her
# session's prior_turn_count fell from 74 to 65 and the counter from 286 to 130). Each such spawn leaves its admission
# held for good: after 63 of them every spawn is refused root_capacity_exhausted, and no restart frees them.
CONFLICT = "owner attempt predecessor conflicts with the durable admission"


def dangling_threshold(limit):
    """How many admissions left unstarted in a session's log (muse_account.settle_session_subagents) say on their own
    that it is stuck: half the slots the driver gave Muse (limit), 32 at the 64 it gives by default
    (subagent_limit.muse_capacity of the default max_subagents)."""
    return max(1, limit // 2)


def stuck_line(limit=MUSE_SLOTS, seen=False):
    """The notice an AI gets, once a host, when its Muse session can no longer start workers. seen: this host saw the
    cause, a sub-agent call failed with Muse's admission conflict or the session's turn count went down; else only
    admissions left unstarted were seen, and the line says no more than that."""
    if seen:
        return ("This conversation's saved Muse state cannot start new workers: after Muse resumed it from an older "
                "checkpoint, the ids of new sub-agents collide with ones it still holds (\"" + CONFLICT + "\"), and "
                f"each failed spawn also uses up one of Muse's {limit} slots for good. Stop spawning sub-agents, and ask "
                "the person for a fresh session.")
    return (f"Muse is holding some of its {limit} sub-agent slots for sub-agents that never started, and it does not "
            "release them, so this conversation may not be able to start new workers. Stop spawning sub-agents, and "
            "ask the person for a fresh session.")


def full_line(live):
    """The line an AI gets, once a host, when Muse refuses a spawn as full while few of its sub-agents run here and
    nothing this host saw says why: it names no cause, since a refusal alone does not show one."""
    return (f"Muse refused your sub-agent spawn as full (root_capacity_exhausted) while only {live} of your sub-agents "
            "are running here. If this keeps happening, tell the person.")


def conflicted(method, item):
    """Whether a sub-agent tool call (subagent_*) failed with Muse's admission conflict (CONFLICT), read in its failure
    reason, else its output. Only a failed call of Muse's sub-agent tools: an answer that succeeded may quote the words
    (a child's summary), and any other tool's output is the AI's own work (a shell command that greps a log holding the
    words and exits non-zero), so neither says anything of the session."""
    if (method != "item/completed" or not isinstance(item, dict) or item.get("kind") != "toolCall"
            or not isinstance(item.get("tool"), str) or not item["tool"].startswith("subagent_")
            or item.get("status") != "failed"):
        return False
    reason = item.get("failureReason")
    said = reason if isinstance(reason, str) and reason else item.get("visibleOutput")
    return isinstance(said, str) and CONFLICT in said

# Muse's answer to a sub-agent tool call (subagent_status, subagent_wait, subagent_cancel and the rest) naming a child it
# no longer knows: the child is no longer Muse's to run, so it holds nothing and runs nothing, whatever its item said
# last (an AI's 27 children read accepted for 11 hours on 2026-12-08 while status, wait and cancel all said
# target_missing).
MISSING = "target_missing"


def _says_missing(value, depth=0, words=False):
    """Whether Muse's answer says target_missing: a whole value of its JSON (its status, code or reason), never a part
    of one, so a child's summary that mentions the word is not read as one; or, with words (a failure's reason, which
    is Muse's own text), a word of a text that is no JSON."""
    if isinstance(value, dict):
        return depth < 4 and any(_says_missing(v, depth + 1) for v in value.values())
    if isinstance(value, list):
        return depth < 4 and any(_says_missing(v, depth + 1) for v in value)
    if not isinstance(value, str):
        return False
    if value == MISSING:
        return True
    if depth == 0:
        try:
            return _says_missing(json.loads(value), 1)
        except ValueError:
            return words and re.search(r"(?<![A-Za-z0-9_])" + MISSING + r"(?![A-Za-z0-9_])", value) is not None
    return False


def disowned(method, item):
    """The subagentId a failed sub-agent tool call (any subagent_* but subagent_spawn) named, when Muse answered it
    target_missing; else None. A call that did not fail drops nothing, whatever its answer mentions: a misread would
    drop a live child, and with it the count that keeps its host (backends.MuseAgents, SpawnSlots.update; models/SpawnSlots.tla Disown)."""
    if (method != "item/completed" or not isinstance(item, dict) or item.get("kind") != "toolCall"
            or not isinstance(item.get("tool"), str) or not item["tool"].startswith("subagent_")
            or item["tool"] == "subagent_spawn" or item.get("status") != "failed"):
        return None
    try:
        args = json.loads(item.get("args") or "{}")
    except (TypeError, ValueError):
        return None
    child = args.get("subagent_id") if isinstance(args, dict) else None
    if not isinstance(child, str) or not child:
        return None
    if _says_missing(item.get("visibleOutput")) or _says_missing(item.get("failureReason"), words=True):
        return child
    return None


def running_readout(harness, labels, programs=0, limit=None):
    """The sub-agent readout of a harness that reports no slot count to nexus (every one but Muse): how many run and
    who holds them, each by the label its harness gave it at its start ("unlabelled" where it gave none), the AI's
    background programs, counted, and the limit the driver gave the harness (ais.json max_subagents; None for a
    harness with no setting for it, subagent_limit). The words are defined once, in tests/driver/slots_cases.json, and
    said the same by the Claude driver (drivers/claude/src/slots.ts runningReadout)."""
    line = f"Sub-agents: {len(labels) or 'none'} running"
    if programs:
        line += f", and {programs} background program{'' if programs == 1 else 's'}"
    line += (f"; at most {limit} at once." if limit is not None
             else f"; {harness} has no setting for how many run at once, so nexus sets none.")
    rows = [f"- {label or 'unlabelled'}" for label in labels[:SHOWN]]
    if len(labels) > SHOWN:
        rows.append(f"- and {len(labels) - SHOWN} more")
    return line + ("\nHeld by:\n" + "\n".join(rows) if rows else "")


class SpawnSlots:
    """The slots of one Muse AI's sub-agents, across the hosts its driver starts (models/SpawnSlots.tla: held,
    refused, notice)."""

    def __init__(self, limit=MUSE_SLOTS):
        self.limit = limit
        self.occupied = None    # what Muse's last refusal said was in use, when it said
        self.holders = {}       # subagentId -> (label, objective, status)
        self.refused = False    # a refusal the AI has not been told is over
        self.notice = False     # the free-slot line, owed to the AI's next turn
        self.stuck = False      # the stuck-session line was told, or is owed, on this host
        self.stuck_owed = False # the stuck-session line, owed to the AI's next turn
        self.evidence = None    # what this host saw of a session that cannot start workers (a conflict, or
                                # admissions its log left unstarted), for a refusal with few live children to lean on
        self.full_told = False  # the neutral full-while-few line (full_line) was said on this host
        self.seen = False       # a conflict or a rewind was seen, on this host or the one that owes the stuck line:
                                # the stuck line names the cause (stuck_line)

    def used(self):
        return 1 + len(self.holders)

    def restart(self):
        """A new host: the driver closed every sub-agent the roster held (backends.muse_sweep), so every slot of a
        refused AI is free, and its next turn is told (Restart)."""
        self.holders.clear()
        if self.refused:
            self.refused, self.notice = False, True
        # The stuck-session line is said once a host: a new one may say it again, unless it is still owed. What the
        # last host saw is that host's: the new one's settle read (backends.muse_settled) says it again if it holds.
        self.stuck = self.stuck_owed
        self.evidence, self.full_told = None, False
        self.seen = self.seen and self.stuck_owed

    def stuck_once(self):
        """Whether the stuck-session line is still to be said on this host; it is not again until the next."""
        if self.stuck:
            return False
        self.stuck = True
        return True

    def take_stuck(self):
        """The stuck-session line for a turn that starts, once."""
        if not self.stuck_owed:
            return None
        self.stuck_owed = False
        return stuck_line(self.limit, self.seen)

    def update(self, method, params):
        """Takes one notification on the root's session; returns "refused" when it is a refused spawn of the root,
        "freed" when it ends a holder while a refusal stands (the AI is owed the free-slot line), else None."""
        item = params.get("item")
        if method not in ("item/started", "item/updated", "item/completed") or not isinstance(item, dict):
            return None
        if item.get("kind") == "toolCall" and item.get("tool") == "subagent_spawn" and method == "item/completed":
            if REFUSAL not in json.dumps(item):
                return None
            seen = _numbers(item, {})
            if seen.get("limit", 0) > 0:
                self.limit = seen["limit"]
            self.occupied = seen.get("occupied")
            self.refused, self.notice = True, False
            return "refused"
        gone = disowned(method, item)
        if gone is not None:
            # Muse no longer knows the child: it leaves the holders. Whether Muse still counts it against the root's
            # slots is Muse's; no free-slot line is owed for it (the readout's "Muse counted" line says what Muse saw).
            self.holders.pop(gone, None)
            return None
        child = item.get("subagentId")
        if item.get("kind") != "subagent" or not isinstance(child, str):
            return None
        status = item.get("controlStatus")
        if status not in ENDED and not (method == "item/completed" and status is None):
            label = item.get("agentPath") or item.get("role") or child
            self.holders[child] = (label, item.get("objective") or "", status or "starting")
            return None
        if self.holders.pop(child, None) is None or not self.refused:
            return None
        return "freed"

    def told(self, said):
        """After a "freed": said is whether the running turn took the free-slot line; if not, the next turn gets it."""
        self.refused = False
        self.notice = not said

    def take_notice(self):
        """The free-slot line for a turn that starts, once (Start); never on a host whose session is stuck, where each
        spawn keeps another slot (the stuck-session line is said, or owed, instead)."""
        if not self.notice:
            return None
        self.notice = False
        return None if self.stuck else FREE

    def readout(self):
        """Used, limit and the holders, in a few lines."""
        used = self.used()
        line = f"Sub-agent slots: {used} of {self.limit} in use (your own turn holds one)."
        if self.occupied is not None and self.occupied > used:
            line += (f" Muse counted {self.occupied} at its last refusal: {self.occupied - used} held by sub-agents"
                     " this driver did not see start (subagent_status lists them).")
        rows = [f"- {label} ({status}): {objective[:120]}" if objective else f"- {label} ({status})"
                for label, objective, status in list(self.holders.values())[:SHOWN]]
        if len(self.holders) > SHOWN:
            rows.append(f"- and {len(self.holders) - SHOWN} more")
        if rows:
            line += "\nHeld by:\n" + "\n".join(rows)
        return line

    def refusal(self):
        """The readout steered into the turn after a refused spawn."""
        return ("Muse refused your sub-agent spawn: root_capacity_exhausted. " + self.readout() +
                "\nnexus tells you when a slot frees, in this turn or at your next one: no need to poll. To free one"
                " now, cancel a sub-agent you no longer need (subagent_cancel).")
