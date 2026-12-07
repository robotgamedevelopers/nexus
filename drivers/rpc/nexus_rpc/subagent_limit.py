"""How many sub-agents an AI runs at once, handed to its harness (owner, 2026-12-06: "Please increase all AIs so they
can have up to 1024 child agents per-session. OK?").

The server gives the driver --max-subagents <n> (ais.json max_subagents, 1024 unless it says; docs/accounts.md "How many
sub-agents an AI runs"). Each harness takes it by its own setting, read from the harness itself (the cases and where
each was read: tests/driver/subagent_limit_cases.json):
- Codex: -c agents.max_concurrent_threads_per_session=<n>, the sub-agents with the root's own thread not counted
  (codex-rs config; multi-agent v2 counts the root's one on top);
- Grok: GROK_MAX_CONCURRENT_SUBAGENTS=<n> in its environment (its subagents.max_concurrent);
- Muse: -c agents.execution_capacity=<min(n + 1, 64)>, whose capacity counts the root's own slot and has a hard vendor
  ceiling of 64 (63 sub-agents + 1 root; Muse 1.4.25 refuses > 64 at startup; spawn_slots.MUSE_SLOTS);
- Antigravity: none. agy's flags, settings and environment name no limit on concurrent sub-agents, so nothing is set
  and its readout says so.
Pure: the caller spawns.
"""

# The sub-agents an AI runs at once when the server gives no --max-subagents (an older server), and the most it may.
DEFAULT = 1024
MOST = 1024
# Muse 1.4.25's hard validation ceiling on agents.execution_capacity (63 concurrent sub-agents + 1 root slot).
MUSE_MOST_CAPACITY = 64

# Each harness's setting: ("env", name) or ("config", key, added, ceiling), None for a harness that has none.
KNOBS = {
    "codex": ("config", "agents.max_concurrent_threads_per_session", 0, None),
    "grok": ("env", "GROK_MAX_CONCURRENT_SUBAGENTS"),
    "muse": ("config", "agents.execution_capacity", 1, MUSE_MOST_CAPACITY),
    "antigravity": None,
}


def parse(value):
    """The --max-subagents value as a whole number from 1 to MOST, or ValueError saying what it takes."""
    if not value.isdigit() or not 1 <= int(value) <= MOST:
        raise ValueError(f"--max-subagents {value} is not a whole number from 1 to {MOST}")
    return int(value)


def knob(harness):
    """The name of `harness`'s setting, or None where it has none."""
    k = KNOBS.get(harness)
    return k[1] if k else None


def muse_capacity(limit):
    """Muse's agents.execution_capacity for `limit` sub-agents: its own turn's slot and theirs, clamped to Muse
    1.4.25's 64-slot ceiling (63 sub-agents + 1 root; spawn_slots.SpawnSlots)."""
    return min(limit + 1, MUSE_MOST_CAPACITY)


def apply(harness, limit, command, env):
    """`command` (the harness's, from its chat_command) and `env` (its environment, changed in place) with `limit`
    handed over by `harness`'s own setting; the command returned, the same list when the setting is an environment
    variable or there is none."""
    k = KNOBS.get(harness)
    if k is None:
        return command
    if k[0] == "env":
        env[k[1]] = str(limit)
        return command
    value = limit + k[2]
    if k[3] is not None:
        value = min(value, k[3])
    return [*command, "-c", f"{k[1]}={value}"]
