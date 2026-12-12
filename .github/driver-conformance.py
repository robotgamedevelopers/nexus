#!/usr/bin/env python3
"""Run the existing offline PR suite once and require a pass for each driver contract."""

import argparse
from collections import Counter
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
DRIVERS = {"rpc": {"codex", "grok", "antigravity", "muse"}, "claude": {"claude"}}
# Paired by behaviour, with the exact unittest id and Node test title. Renaming a required test
# means changing its binding here. A file-level pass cannot stand in for an individual case.
CASES = {
    "startup": (
        "test_agents_md_cases.AgentsMdCases.test_the_block_reaches_each_harness_once_as_that_harness_takes_it",
        "the block rides the startup context of a fresh and a resumed Claude session, once, and the query appends it"),
    "slots": (
        "test_slots_cases.SlotsCases.test_every_case_of_this_drivers_harnesses",
        "the corpus has Claude cases, and the driver answers each one"),
    "quota": (
        "test_quota_cases.QuotaCases.test_each_refusal_is_one_usage_limit_with_its_reset_and_no_text",
        "each Claude refusal is one usage limit with its reset time and no text"),
    "health": (
        "test_health_cases.HealthCases.test_every_case_of_this_drivers_harnesses",
        "the driver answers every Claude case through its own nexus_health"),
    "ask_secret": (
        "test_secret_tool.Asking.test_round_trip_and_busy",
        "a second concurrent nexus_ask_secret is refused busy locally while the first stays open"),
    "bus_send": (
        "test_driver.NotesTools.test_a_timer_goes_only_to_a_server_that_repeats",
        "nexus_bus_send from a turn the harness began itself, with no nexus turn open, sends as the last turn"),
    "bus_delivery": (
        "test_driver.DeliveryQuery.test_delivery_takes_the_sent_id",
        "nexus_bus_status delivery asks where a sent message is, by the id its send receipt gave"),
    "wake": (
        "test_wake_walk.WakeWalk.test_the_same_seed_writes_the_same_trace",
        "wake: a send that crosses the wake carries Claude's own turn first, then its prompt; one wake per batch"),
    "catalog": (
        "test_refresh_catalog.RefreshCatalog.test_model_list_is_daily_per_account_and_generation",
        "the driver gives Claude the SDK value a catalog name maps to, at the start and on a switch"),
    "stop": (
        "test_driver.Protocol.test_stop_and_continue",
        "a stop mid-turn interrupts the query; its result closes the turn as stopped"),
    "stop_children": (
        "test_driver.Protocol.test_stop_ends_a_tool_command_in_its_own_group",
        "a stop is the one thing that ends the agents: Claude stops a background agent on an interrupt (recorded)"),
    "resume": (
        "test_driver.Protocol.test_context_survives_a_stop",
        "context survives a stop: the fresh driver resumes the stopped one's session, and the next prompt goes there"),
    "steer": (
        "test_driver.Protocol.test_native_steer_goes_into_the_running_turn",
        "steer: one the query has not read when the turn ends waits again on the server"),
    "timeout": (
        "test_own_timeout.Helper.test_a_helper_call_waits_for_its_own_timeout_and_says_when_it_ran_out",
        "a helper call that runs out says it timed out, with its limit, never that it failed"),
    "goal": (
        "test_codex_goal.Goals.test_idle_set_and_autonomous_work_use_no_model_prompt",
        'goal: Claude\'s "Goal set" is reported as the goal it holds, and its clear as cleared'),
}


def require_roster(name, names):
    expected = set.union(*DRIVERS.values())
    if names != expected:
        raise ValueError(f"{name}: missing {sorted(expected - names)}, unassigned {sorted(names - expected)}")


def check_corpora():
    # The RPC startup test also checks the production BACKENDS registry against these cases.
    for family in ("agents_md", "slots", "quota", "health"):
        data = json.loads((ROOT / "tests/driver" / f"{family}_cases.json").read_text(encoding="utf-8"))
        require_roster(family, {case["harness"] for case in data["cases"]})


def passed(driver, line):
    if driver == "rpc":
        match = re.fullmatch(r"ok\s+\d+\.\d+s\s+(\S+)", line)
    else:
        # node-tests.sh supports both of Node's default reporters, TAP and spec.
        match = re.fullmatch(r"ok \d+ - (.+)", line) or re.fullmatch(r"✔ (.+) \([\d.]+ms\)", line)
    return match[1] if match else None


def require_passes(driver, counts):
    expected = {name: pair[0 if driver == "rpc" else 1] for name, pair in CASES.items()}
    if driver == "rpc":
        expected["backend_roster"] = (
            "test_agents_md_cases.AgentsMdCases.test_every_harness_has_a_case_and_every_case_a_driver")
    missing = [f"{name} ({counts[test]} passes): {test}" for name, test in expected.items() if counts[test] != 1]
    if missing:
        raise ValueError(f"{driver}: expected one pass per contract\n" + "\n".join(missing))
    return sorted(expected)


def run(driver):
    check_corpora()
    if driver == "rpc":
        command = [sys.executable, ".github/python-tests.py", "--tier", "pr", "--start", "drivers/rpc"]
        cwd = ROOT
    else:
        command = ["bash", "../../.github/node-tests.sh", "npm", "test"]
        cwd = ROOT / "drivers/claude"
    counts = Counter()
    with subprocess.Popen(command, cwd=cwd, stdout=subprocess.PIPE, text=True, encoding="utf-8") as child:
        for line in child.stdout:
            print(line, end="", flush=True)
            test = passed(driver, line.rstrip())
            if test:
                counts[test] += 1
    if child.returncode:
        raise ValueError(f"{driver}: suite exited {child.returncode}")
    contracts = require_passes(driver, counts)
    print(f"{driver} ({', '.join(sorted(DRIVERS[driver]))}): passed {', '.join(contracts)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("driver", choices=DRIVERS)
    try:
        run(parser.parse_args().driver)
    except ValueError as error:
        sys.exit(f"driver conformance: {error}")
