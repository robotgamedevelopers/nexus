"""How many sub-agents an AI runs at once, handed to its harness (Glenn, 2026-12-05: "I would like you to do this, when
you run claude inside nexus. Also, for all other AIs. They should each have 32 max (this should be configurable).").

The server gives the driver --max-subagents <n> (ais.json max_subagents, 32 unless it says; docs/accounts.md "How many
sub-agents an AI runs"). Each harness takes it by its own setting, read from the harness itself (the cases and where
each was read: tests/driver/subagent_limit_cases.json):
- Codex: -c agents.max_concurrent_threads_per_session=<n>, the sub-agents with the root's own thread not counted
  (codex-rs config; multi-agent v2 counts the root's one on top);
- Grok: GROK_MAX_CONCURRENT_SUBAGENTS=<n> in its environment (its subagents.max_concurrent);
- Muse: -c agents.execution_capacity=<n + 1>, whose capacity counts the root's own slot (spawn_slots.MUSE_SLOTS);
- Antigravity: none. agy's flags, settings and environment name no limit on concurrent sub-agents, so nothing is set
  and its readout says so.
Pure: the caller spawns.
"""

# The sub-agents an AI runs at once when the server gives no --max-subagents (an older server), and the most it may.
DEFAULT = 32
MOST = 1024

# Each harness's setting: ("env", name) or ("config", key, added), None for a harness that has none.
KNOBS = {
    "codex": ("config", "agents.max_concurrent_threads_per_session", 0),
    "grok": ("env", "GROK_MAX_CONCURRENT_SUBAGENTS"),
    "muse": ("config", "agents.execution_capacity", 1),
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
    return [*command, "-c", f"{k[1]}={limit + k[2]}"]


def muse_capacity(limit):
    """Muse's agents.execution_capacity for `limit` sub-agents: its own turn's slot and theirs (spawn_slots.SpawnSlots)."""
    return limit + 1
