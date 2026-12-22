"""Account-scoped Muse browser login, subscription checks, and chat-only sessions."""

import asyncio
import errno
import fcntl
import json
import logging
import os
import re
import secrets
import stat
import time
from contextlib import ExitStack, contextmanager

from .account_runtime import DIRECTORY, process_env

from .backends import Failure
from .worker_types import DEFAULT_EFFORT, child_choice, offered, slug, worker_types

SUPPORTS_LIMIT = True


# What every Muse sub-agent is told about its tools. Muse's own prompt for a child, from --disable-shell and
# --disable-write, says "Shell execution is disabled for this session. Work read-only", and a child gets none of the
# parent's Nexus instructions, so Aurora's children took themselves for read-only though Muse grants each the parent's
# Nexus tools, served by the parent's own MCP server inside the parent's wall (2026-11-30). The parent's instructions
# make every spawn objective begin with this note (subagent_instructions).
CHILD_TOOLS_NOTE = (
    "Your tools: your shell is the nexus MCP tool mcp__nexus__project_shell, which runs in your parent's project; "
    "reach fleet machines with mcp__nexus__nexus_ssh and run work on a bench with mcp__nexus__nexus_reserve. Muse's "
    "line that shell execution or file writes are disabled is about Muse's own tools only and does not apply to "
    "these: use them.")


# Muse 1.4.25 honors `model` and `effort` on Agent Definitions in `.agents/agents/<name>.md` of a `--trust-workspace`
# room on the native `subagent_spawn` lane (`tbh_config::agent_definitions`, verified against Muse 1.4.25 `muse serve`).
# Omitting `tools` (`definition_tool_mode: "all"`) keeps the session's served MCP tools and sub-agent control tools
# while `--disable-shell`, `--disable-write` and `_EXCLUDED` leave no Muse workspace tool enabled.
SUBAGENT_AGENTS = (
    ("general-purpose", "muse-spark-1.3", "medium",
     "General-purpose sub-agent with the session's nexus tools, running muse-spark-1.3 at medium effort."),
    ("spark", "muse-spark-1.3", "medium",
     "Sub-agent with the session's nexus tools, running muse-spark-1.3 at medium effort."),
    ("wonder", "muse-wonder-1.0", "medium",
     "Sub-agent with the session's nexus tools, running muse-wonder-1.0 at medium effort."),
)
SUBAGENT_ROLES = {name: (model, effort) for name, model, effort, _ in SUBAGENT_AGENTS}


# Beside them, a type per model the account offers and per effort it offers that model at (the owner, 2026-12-18:
# children on any of the AI's models, at any effort, medium by default; worker_types): <model> at medium, and
# <model>-<effort>, the model's dots as hyphens (muse-ember-1-1, muse-ember-1-1-high), from the account's catalog.
def subagent_agents(catalog=None):
    """The room's agent definitions (name, model, effort, description): the roles above, then worker_types(catalog)."""
    agents = list(SUBAGENT_AGENTS)
    taken = {name for name, *_ in agents}
    for name, (model, effort) in worker_types(catalog).items():
        if name not in taken:
            at = f" at {effort} effort" if effort else ""
            agents.append((name, model, effort, f"Sub-agent with the session's nexus tools, running {model}{at}."))
    return tuple(agents)


def subagent_roles(catalog=None):
    """{role: (model, effort)} of every definition the room has (/agents: backends.MuseAgents)."""
    return {name: (model, effort) for name, model, effort, _ in subagent_agents(catalog)}


def subagent_instructions(catalog=None):
    """The parent's instructions for its sub-agents (driver.Turn): what they have, the types by model and effort the
    account's `catalog` offers, and the note each one is given."""
    rows = [(slug(model), [e for e in efforts if e != DEFAULT_EFFORT]) for model, efforts, _ in offered(catalog)]
    typed = ""
    if rows:
        efforts = list(dict.fromkeys(e for _, levels in rows for e in levels))
        typed = (" Or name a model as the agent type, at medium: " + ", ".join(name for name, _ in rows)
                 + (f"; add -<effort> ({', '.join(efforts)}) for another effort the model offers." if efforts else "."))
    return ("\nYou can start sub-agents with subagent_spawn (default general-purpose or spark: muse-spark-1.3, medium"
            " effort; wonder: muse-wonder-1.0, medium): each has your nexus tools and no others." + typed
            + " " + child_choice() + " They keep running"
            " after your reply ends, and when they finish nexus gives you their results in a new turn. A sub-agent"
            " does not see these instructions, and Muse tells it its shell is disabled: begin every subagent_spawn"
            " objective with this note, word for word, then the task:\n" + CHILD_TOOLS_NOTE)


def login_command(binary, home):
    return [str(binary), "login"]


# Muse's sub-agent tools (its MSP: a child agent of the session, with the session's tools and the same approvals).
SUBAGENT_TOOLS = ("subagent_spawn", "subagent_status", "subagent_send_message", "subagent_wait",
                  "subagent_read_result", "subagent_cancel")
# Every other built-in tool of Muse 1.4.25's default toolset with its shell and writes off
# (fixtures/muse-1.4.25-default-tools.json). An excluded tool is gone from the session, not only from the model's
# list: a call to one is "unknown tool". write_todos, a plan kept in the session, cannot be excluded by name.
_EXCLUDED = ("workflow", "read_file", "search", "read_memory", "work_stop", "work_list", "monitor", "cron_create",
             "cron_delete", "cron_list", "get_goal", "create_goal", "update_goal", "report_progress", "read_skill",
             "snooze_reminder")


def _agent_definition(name, model, effort, description):
    return (
        "---\n"
        f"name: {name}\n"
        f"description: {description}\n"
        f"model: {model}\n"
        + (f"effort: {effort}\n" if effort else "")
        + "---\n"
        "Complete the delegated task using only the effective capabilities supplied for this agent. Return a concise"
        " result to the parent.\n\n"
        f"{CHILD_TOOLS_NOTE}\n"
    )


@contextmanager
def _room_directory(room, parts=(), *, create=True):
    """Pin `room` and each directory in `parts` with O_NOFOLLOW (`DIRECTORY`), requiring owner-only 0o700 dirs."""
    try:
        fd = os.open(room, DIRECTORY)
    except OSError as err:
        raise Failure("Muse needs a private chat directory owned by the nexus server.") from err
    try:
        info = os.fstat(fd)
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
            raise Failure("Muse needs a private chat directory owned by the nexus server.")
        for part in parts:
            if create:
                try:
                    os.mkdir(part, 0o700, dir_fd=fd)
                except FileExistsError:
                    pass
                except OSError as err:
                    raise Failure("Muse needs a private chat directory owned by the nexus server.") from err
            try:
                child = os.open(part, DIRECTORY, dir_fd=fd)
            except FileNotFoundError:
                if not create:
                    yield None
                    return
                raise Failure("Muse needs a private chat directory owned by the nexus server.") from None
            except OSError as err:
                raise Failure("Muse needs a private chat directory owned by the nexus server.") from err
            os.close(fd)
            fd = child
            info = os.fstat(fd)
            if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
                raise Failure("Muse needs a private chat directory owned by the nexus server.")
        yield fd
    finally:
        os.close(fd)


def _write_config(fd, name, content):
    tmp = ".nexus-" + secrets.token_hex(12)
    writer = os.open(tmp, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600, dir_fd=fd)
    try:
        with os.fdopen(writer, "w", encoding="utf-8") as stream:
            stream.write(content)
        os.replace(tmp, name, src_dir_fd=fd, dst_dir_fd=fd)
    finally:
        try:
            os.unlink(tmp, dir_fd=fd)
        except FileNotFoundError:
            pass


_AGENT_FILE = re.compile(r"[a-z][a-z0-9-]{0,127}\.md\Z")


def _sync_room_agents(room, *, enabled, catalog=None):
    """The room's agent definitions (subagent_agents), each written whole; with the account's `catalog`, those of a
    model or effort no longer offered are removed. With none (no catalog read yet), the typed ones there are kept.
    The room is the driver's own: every agent definition in it is one it wrote."""
    agents = subagent_agents(catalog)
    if enabled:
        with _room_directory(room, (".agents", "agents"), create=True) as fd:
            for name, model, effort, description in agents:
                _write_config(fd, f"{name}.md", _agent_definition(name, model, effort, description))
            if catalog is not None:
                keep = {f"{name}.md" for name, *_ in agents}
                for entry in os.listdir(fd):
                    if _AGENT_FILE.fullmatch(entry) and entry not in keep:
                        try:
                            os.unlink(entry, dir_fd=fd)
                        except FileNotFoundError:
                            pass
    else:
        with _room_directory(room, (".agents", "agents"), create=False) as fd:
            if fd is not None:
                for entry in os.listdir(fd):
                    if _AGENT_FILE.fullmatch(entry):
                        try:
                            os.unlink(entry, dir_fd=fd)
                        except FileNotFoundError:
                            pass


_SESSION_ID = re.compile(r"^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\Z")
_DATE_PARTS = (re.compile(r"^\d{4}\Z"), re.compile(r"^\d{2}\Z"), re.compile(r"^\d{2}\Z"))
_SETTLED_SUBAGENT = frozenset(("resultReady", "closed"))


def _open_owned_dir(path_or_name, *, dir_fd=None):
    fd = os.open(path_or_name, DIRECTORY, dir_fd=dir_fd)
    try:
        info = os.fstat(fd)
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid():
            raise PermissionError("Muse session directory is not owned by the nexus server.")
        return fd
    except BaseException:
        os.close(fd)
        raise


def _find_session_dir_fd(home, session_id):
    """Open `<home>/.local/share/muse/sessions/<YYYY>/<MM>/<DD>/<session_id>` with `O_NOFOLLOW`, or return `None`."""
    fd = _open_owned_dir(home)
    try:
        for part in (".local", "share", "muse", "sessions"):
            nxt = _open_owned_dir(part, dir_fd=fd)
            os.close(fd)
            fd = nxt
    except OSError:
        os.close(fd)
        return None

    def walk_dates(parent_fd, depth):
        if depth == len(_DATE_PARTS):
            try:
                return _open_owned_dir(session_id, dir_fd=parent_fd)
            except OSError:
                return None
        pattern = _DATE_PARTS[depth]
        try:
            names = sorted(name for name in os.listdir(parent_fd) if pattern.match(name))
        except OSError:
            return None
        for name in names:
            try:
                child_fd = _open_owned_dir(name, dir_fd=parent_fd)
            except OSError:
                continue
            try:
                found = walk_dates(child_fd, depth + 1)
                if found is not None:
                    return found
            finally:
                os.close(child_fd)
        return None

    try:
        return walk_dates(fd, 0)
    finally:
        os.close(fd)


class Settled(list):
    """What settle_session_subagents did and saw: the children it closed (the list itself), and, from the same read of
    session.jsonl, rewound, the prior_turn_count of the last two session.resumed records when the later is the lower
    (in Aurora's incident, Muse had resumed the session from an older checkpoint; what the field counts was never
    recorded, so alone it says nothing), else None, and dangling, the children whose last attempt Muse admitted and
    never started. Both are for the driver's log alone (logged there by settle_session_subagents): neither is a
    spawn seen to fail, an admission its host's end cut off reads the same as one that failed, and they stay in the
    log for the life of the session, so nothing is said to the AI of them (models/SpawnSlots.tla UnseenSpec)."""

    def __init__(self, closed=(), rewound=None, dangling=()):
        super().__init__(closed)
        self.rewound = rewound
        self.dangling = list(dangling)


def _prior_turns(payload):
    """A session.resumed record's prior_turn_count, in its payload or the record or event the payload carries."""
    for where in (payload, payload.get("record"), payload.get("event")):
        if isinstance(where, dict) and type(where.get("prior_turn_count")) is int:
            return where["prior_turn_count"]
    return None


def settle_session_subagents(home, session_id):
    """Mark unfinished durable sub-agents `closed` in `session.jsonl` before `muse serve` resumes `session_id`.

    Muse 1.4.25's `subagent/close` sets `owner_state` to `"closed"` on a crashed `recoveryPending` child without
    writing `subagent.control.status_updated` (`"control_status": "closed"`): `subagent/list` and Muse's root
    execution pool (`agents.execution_capacity`) keep counting the child as `recoveryPending` while rejecting later
    `subagent/close` and `subagent/resume` calls with `owner_already_closed` (rough edge re-f1cfac82). Acquiring
    Muse's non-blocking `.session.lock` lease while no host is up and appending `status_updated` (`"closed"`) for
    every child not yet `resultReady` or `closed` folds them cleanly on `session/resume` and frees their slots.

    The same read also notes two things, writes nothing to Muse's file for them, and says each in one line of the
    driver's log and nowhere else (Aurora, 2026-12-21: Muse resumed her session from an older checkpoint, its
    sub-agent id counter went back with it, and each new spawn whose id collided with an owner it still held was
    admitted and never started): the last two `session.resumed` records' `prior_turn_count` going down (74, then 65;
    what that field counts was never recorded), and the children whose last attempt was admitted and never started
    (`attempt_admitted`, then no `start_attested`), which an ordinary spawn cut off by its host's end leaves too.
    Returns a Settled: the children closed, with what the read saw.
    """
    if not isinstance(session_id, str) or not _SESSION_ID.match(session_id):
        return Settled()
    from .backends import uuid7

    try:
        session_fd = _find_session_dir_fd(home, session_id)
    except OSError:
        return Settled()
    if session_fd is None:
        return Settled()

    with ExitStack() as cleanup:
        cleanup.callback(os.close, session_fd)
        try:
            lock_fd = os.open(".session.lock", os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600, dir_fd=session_fd)
        except OSError:
            return Settled()
        cleanup.callback(os.close, lock_fd)
        lock_info = os.fstat(lock_fd)
        if not stat.S_ISREG(lock_info.st_mode) or lock_info.st_uid != os.getuid():
            return Settled()
        try:
            fcntl.flock(lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            return Settled()
        cleanup.callback(fcntl.flock, lock_fd, fcntl.LOCK_UN)

        try:
            log_fd = os.open("session.jsonl", os.O_RDWR | os.O_NOFOLLOW, dir_fd=session_fd)
        except OSError:
            return Settled()
        cleanup.callback(os.close, log_fd)
        info = os.fstat(log_fd)
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid() or info.st_size <= 0:
            return Settled()
        if os.pread(log_fd, 1, info.st_size - 1) != b"\n":
            return Settled()

        state = {}
        order = []
        last_seq = 0
        last_ts = 0
        resumed = []        # each session.resumed record's prior_turn_count, in order
        admitted = {}       # child: its last control record is attempt_admitted, or that and then closed
        try:
            os.lseek(log_fd, 0, os.SEEK_SET)
            with os.fdopen(os.dup(log_fd), "r", encoding="utf-8") as stream:
                for raw in stream:
                    line = raw.strip()
                    if not line:
                        continue
                    obj = json.loads(line)
                    if not isinstance(obj, dict):
                        continue
                    seq = obj.get("sequence")
                    if type(seq) is int and seq > last_seq:
                        last_seq = seq
                    ts = obj.get("recorded_at")
                    if type(ts) is int and ts > last_ts:
                        last_ts = ts
                    pt = obj.get("payload_type")
                    payload = obj.get("payload")
                    if pt == "session.resumed" and isinstance(payload, dict):
                        resumed.append(_prior_turns(payload))
                    rec = payload.get("record") if isinstance(payload, dict) else None
                    if not isinstance(rec, dict):
                        continue
                    child = rec.get("subagent_id")
                    if not isinstance(child, str) or not child:
                        continue
                    if child not in state:
                        order.append(child)
                    if isinstance(pt, str) and pt.startswith("subagent.control."):
                        # An admission stays dangling until another control record of the child follows it; only the
                        # closed this function appends (or Muse's own, which reads the same) leaves it dangling.
                        closing = pt == "subagent.control.status_updated" and rec.get("control_status") == "closed"
                        admitted[child] = (pt == "subagent.control.attempt_admitted"
                                           or (closing and admitted.get(child, False)))
                    if pt in ("subagent.control.spawn_accepted", "subagent.control.attempt_admitted"):
                        state[child] = "accepted"
                    elif pt == "subagent.control.status_updated":
                        cs = rec.get("control_status")
                        if isinstance(cs, str) and cs:
                            state[child] = cs
                    elif pt == "subagent.control.recovery_available":
                        state[child] = "recoveryPending"
                    elif pt == "subagent.control.result_ready":
                        state[child] = "resultReady"
        except (OSError, UnicodeDecodeError, ValueError, RecursionError):
            return Settled()

        # A child's records before its first state-setting one each add it again: once each, so no child is closed
        # twice, nor counted twice as dangling.
        order = list(dict.fromkeys(order))
        rewound = (tuple(resumed[-2:]) if len(resumed) >= 2 and None not in resumed[-2:]
                   and resumed[-1] < resumed[-2] else None)
        dangling = [child for child in order if admitted.get(child)]
        if rewound is not None:
            logging.warning("muse: session %s: its turn count went down (prior_turn_count %d, then %d)",
                            session_id, rewound[0], rewound[1])
        if dangling:
            logging.warning("muse: session %s: %d sub-agent admission%s in its log never started",
                            session_id, len(dangling), "" if len(dangling) == 1 else "s")
        unclosed = [child for child in order if state.get(child) not in _SETTLED_SUBAGENT]
        if not unclosed:
            return Settled((), rewound, dangling)

        now_us = max(int(time.time() * 1_000_000), last_ts)
        lines = []
        for child in unclosed:
            last_seq += 1
            now_us += 1
            lines.append(json.dumps({
                "schema_version": 1,
                "id": uuid7(),
                "stream": {"kind": "session", "id": session_id},
                "sequence": last_seq,
                "recorded_at": now_us,
                "record_type": "event",
                "durability": "durable",
                "causation_id": None,
                "payload_type": "subagent.control.status_updated",
                "payload_schema_version": 1,
                "payload": {
                    "kind": "subagent_control",
                    "record": {
                        "kind": "status_updated",
                        "subagent_id": child,
                        "control_status": "closed",
                    },
                },
            }, separators=(",", ":")) + "\n")
        encoded = "".join(lines).encode("utf-8")
        os.lseek(log_fd, 0, os.SEEK_END)
        view = memoryview(encoded)
        written = 0
        while written < len(view):
            written += os.write(log_fd, view[written:])
        os.fsync(log_fd)
        os.fsync(session_fd)
        logging.warning("muse: settled %d unclosed sub-agent%s in session %s before resume: %s",
                        len(unclosed), "" if len(unclosed) == 1 else "s", session_id, ", ".join(unclosed))
        return Settled(unclosed, rewound, dangling)


def chat_command(binary, home, cwd, *, project_socket=None, worker_models=None):
    """`worker_models`: the account's model catalog, for the room's agent types per model and effort (subagent_agents);
    None keeps the typed ones already written."""
    room = home / "room"
    try:
        os.mkdir(room, 0o700)
    except FileExistsError:
        pass
    _sync_room_agents(room, enabled=bool(project_socket), catalog=worker_models)
    # The runtime supplies a private HOME/XDG tree and intentionally omits API keys.
    # --trust-workspace: Muse withholds a session's MCP servers (the tools the driver serves) from an untrusted
    # workspace. The workspace is this private chat room, which holds no skills or rules, and only the driver's
    # sub-agent definitions when project tools are served.
    # The explicit roster removes reminder agents that would otherwise run their own model turns.
    command = [
        str(binary), "serve", "--trust-workspace", "--provider", "meta",
        "--disable-shell", "--disable-write", "--sandbox-network", "restricted",
        "--disable-request-user-input", "--contributor-mode", "off",
    ]
    if project_socket:
        # With the served tools the AI may start sub-agents, which have the same served tools and nothing else
        # (each served call is approved on this session, project_tools.muse_choice). Muse 1.4.25 drops a session's
        # MCP tools from any named run.toolset that lists a built-in tool, so the default toolset stays and every
        # built-in tool but the sub-agent ones is excluded by name. The room's `.agents/agents` definitions pin
        # default `general-purpose` (and `spark`) spawns to `muse-spark-1.3` at `medium` effort while offering
        # `wonder` (`muse-wonder-1.0`, `medium` effort), and a type per model and effort (subagent_agents).
        command += ["-c", 'run.subagent_delegation_mode="auto"',
                    "-c", "run.context_slimming.excluded_tool_names=" + json.dumps(list(_EXCLUDED))]
    else:
        # The empty preset and toolset remove every built-in tool.
        command[5:5] = ["--preset", "empty"]
        command += ["-c", "run.toolset=[]"]
    return command + [
        "-c", "run.reminder_roster=[]",
        "-c", "local_session_messaging.enabled=false",
        "-c", "feature_config.enabled=false",
        "-c", "telemetry.enabled=false",
    ]


async def session_probe(rpc, home):
    """What a turn's start does before its prompt (backends.muse), for a check: initialize, the account as Muse reads
    it, and session/start in the account's room, as a turn starts it. No model turn, no prompt."""
    from .backends import uuid7
    await rpc.call("initialize", {"clientInfo": {"name": "nexus", "version": "1"},
                                  "capabilities": {"experimentalApi": True}})
    await rpc.notify("initialized", {})
    account = await rpc.call("account/read", {})
    if account.get("state") == "loggedOut":
        raise Failure("Muse reports this account is signed out.", "no-credential", revoked=True)
    await rpc.call("session/start", {"commandId": uuid7(), "workspaceRoot": str(home / "room"),
                                     "approvalMode": "denyUnmatched"})


async def subscription_tier(rpc, report_usage=None):
    account = await rpc.call("account/read", {})
    if account.get("state") == "loggedOut":
        raise Failure("Muse reports this account is signed out.", "no-credential", revoked=True)
    if account.get("state") in {"envKey", "apiKey"}:
        raise Failure("Muse requires a browser-linked account for subscription chat.", "no-credential", revoked=True)
    if account.get("state") != "accountLogin" or account.get("credentialRequired") is not True:
        raise Failure("Muse could not verify the browser-linked account.")

    # usage/read is only a cache and may be empty indefinitely on a fresh login.
    # usage/refresh performs a credential mint without opening a chat or using a model.
    result = await rpc.call("usage/refresh", {})
    if result.get("subscriptionActive") is False:
        raise Failure("Muse reports this account has no active subscription.", "no-credential", revoked=True)
    if result.get("subscriptionActive") is not True:
        raise Failure("Muse could not verify an active subscription.")
    if report_usage:
        usage = result.get("usage")
        if not isinstance(usage, dict):
            snapshot = await rpc.call("usage/read", {}, optional=True)
            usage = snapshot.get("usage") if isinstance(snapshot, dict) else None
        report_usage(usage)
    tier = result.get("tierName")
    return tier if isinstance(tier, str) and 0 < len(tier.strip()) <= 128 else "subscription"


@contextmanager
def _store(home, *, create=False):
    # Pin every directory so validation, rename and fsync operate on the same store.
    with ExitStack() as cleanup:
        directory = os.open(home, DIRECTORY)
        cleanup.callback(os.close, directory)
        root = os.fstat(directory)
        if root.st_uid != os.getuid() or root.st_mode & 0o077:
            raise ValueError("Muse needs an owner-only account home.")
        directories = [directory]
        for name in (".config", "muse"):
            if create:
                try:
                    os.mkdir(name, 0o700, dir_fd=directory)
                except FileExistsError:
                    pass
            directory = os.open(name, DIRECTORY, dir_fd=directory)
            cleanup.callback(os.close, directory)
            info = os.fstat(directory)
            if info.st_uid != os.getuid() or info.st_mode & 0o022:
                raise ValueError("Muse has an unsafe credential directory.")
            directories.append(directory)
        yield directories


def _grant(directory, *, sync=False):
    fd = os.open("auth.json", os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=directory)
    with os.fdopen(fd, "rb") as stream:
        info = os.fstat(fd)
        if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid() or info.st_nlink != 1
                or info.st_mode & 0o077 or not 0 < info.st_size <= (1 << 20)):
            raise ValueError("Muse needs a private browser grant.")
        # This is the store shape recognized by Meta's official Muse launcher.
        # Only the recognition decision and non-secret filesystem metadata leave here.
        try:
            raw = stream.read(info.st_size + 1)
            if len(raw) != info.st_size:
                raise ValueError
            grant = json.loads(raw)["providers"]["meta"]
            if (grant["mechanism"] != "oauth" or not isinstance(grant["access_token"], str)
                    or not grant["access_token"]):
                raise ValueError
        except (TypeError, ValueError, KeyError, RecursionError):
            raise ValueError("Muse did not persist a complete browser grant.") from None
        if sync:
            os.fsync(fd)
        return f"{info.st_dev}:{info.st_ino}:{info.st_size}:{info.st_mtime_ns}"


def grant_stamp(home):
    """Return a filesystem change stamp, only for a locally persisted Meta OAuth grant."""
    try:
        with _store(home) as directories:
            return _grant(directories[-1])
    except ValueError:
        return None
    except OSError as err:
        if err.errno in (errno.ENOENT, errno.ENOTDIR, errno.ELOOP, errno.ENXIO, errno.EISDIR):
            return None
        raise


@contextmanager
def staged_login(home, *, resume=None):
    from .enroll import staging_directory

    with staging_directory(home, resume) as staging:
        expected = None

        def promote():
            nonlocal expected
            with _store(staging) as source, _store(home, create=True) as destination:
                try:
                    stamp = _grant(source[-1], sync=True)
                except FileNotFoundError:
                    if expected is None:
                        raise
                else:
                    if expected is not None and stamp != expected:
                        raise ValueError("The approved Muse grant changed during installation.")
                    expected = stamp
                    os.replace("auth.json", "auth.json", src_dir_fd=source[-1], dst_dir_fd=destination[-1])
                if _grant(destination[-1], sync=True) != expected:
                    raise ValueError("The installed Muse grant differs from the approved grant.")
                for directory in reversed(destination):
                    os.fsync(directory)

        yield staging, promote


def check_grant(binary, stage):
    """Fresh, bounded entitlement probe. Only an active browser grant may replace the old one."""
    from .driver import Rpc

    if grant_stamp(stage) is None:
        return False

    async def probe():
        command = chat_command(binary, stage, stage / "room")
        proc = await asyncio.create_subprocess_exec(*command, cwd=stage / "room", env=process_env("muse", stage),
                                                    stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE,
                                                    stderr=asyncio.subprocess.DEVNULL)
        try:
            async with asyncio.timeout(15):
                rpc = Rpc(proc)
                await rpc.call("initialize", {"clientInfo": {"name": "nexus", "version": "1"},
                                              "capabilities": {"experimentalApi": True}})
                await rpc.notify("initialized", {})
                await subscription_tier(rpc)
                return True
        finally:
            if proc.returncode is None:
                try:
                    proc.kill()
                except ProcessLookupError:
                    pass
            await proc.communicate()

    try:
        return asyncio.run(probe())
    except Failure as error:
        if error.revoked:
            return False
    except (TimeoutError, OSError, ValueError, KeyError, TypeError):
        pass
    raise OSError(errno.EAGAIN, "Muse could not confirm the saved grant's subscription yet.")
