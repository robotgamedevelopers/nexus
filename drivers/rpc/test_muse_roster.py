"""A Muse AI's sub-agent roster across the restarts of its Muse host (models/MuseRoster.tla; backends.muse_sweep,
muse_recovered, muse_close), over muse_roster_walk.FakeMuse: Muse 1.4.25's roster and root slots as its records of
2026-11-30 show them. Unit tests: no clock, no socket, no process; each coroutine runs on an event loop of its own."""

import asyncio
import unittest

from muse_roster_walk import FAULTS, SID, FakeMuse, Walk
import served_tables  # noqa: F401 (the driver tables, served as the server serves them)
from nexus_rpc import backends


def run(coroutine):
    loop = asyncio.new_event_loop()
    try:
        return loop.run_until_complete(coroutine)
    finally:
        loop.close()


class Refusing(FakeMuse):
    """A Muse that refuses one method."""

    def __init__(self, cap, refuse):
        super().__init__(cap)
        self.refuse = refuse

    async def call(self, method, params, **kw):
        if method == self.refuse:
            raise backends.Failure(f"muse: {method}: agent_tree_reconciliation_in_progress")
        return await super().call(method, params, **kw)


class Restart(unittest.TestCase):
    def full_pool_then_restart(self):
        """Aurora's evening: a child running, one deferred (accepted, never bound to a session), one whose result is
        ready, and the pool full; then the host stops and a new one starts on the session."""
        muse = FakeMuse(cap=3)
        self.assertTrue(muse.spawn("subagent-1", bound=True))
        self.assertTrue(muse.spawn("subagent-2", bound=False))
        self.assertTrue(muse.spawn("subagent-3", bound=True))
        muse.finish("subagent-3")
        self.assertTrue(muse.spawn("subagent-4", bound=True))
        self.assertFalse(muse.spawn("subagent-5", bound=True))      # root_capacity_exhausted
        muse.crash()
        muse.start()
        return muse

    def test_a_restart_frees_the_slots_of_ready_and_accepted_children_and_a_spawn_succeeds(self):
        muse = self.full_pool_then_restart()
        closed = run(backends.muse_sweep(muse, SID))
        self.assertEqual(sorted(closed), ["subagent-1", "subagent-2", "subagent-4"])
        self.assertEqual(muse.held(), set())
        self.assertEqual(muse.roster["subagent-3"], "ready")        # its result stays readable
        self.assertTrue(muse.spawn("subagent-5", bound=True))

    def test_without_the_sweep_the_restart_leaves_the_pool_full(self):
        # The driver before: the rows of the stopped host hold every slot, and Muse's recovery scan passes the
        # deferred one over, so even after the scan the spawn is refused.
        muse = self.full_pool_then_restart()
        for k in muse.foldable():
            muse.fold(k)
        self.assertEqual(muse.held(), {"subagent-1", "subagent-2", "subagent-4"})
        self.assertFalse(muse.spawn("subagent-5", bound=True))

    def test_the_sweep_closes_rows_muse_has_not_folded_yet(self):
        # Muse's recovery scan runs after session/resume answers: the rows still read running at the list.
        muse = self.full_pool_then_restart()
        statuses = {row["subagentId"]: row["controlStatus"]
                    for row in run(muse.call("subagent/list", {"sessionId": SID}))["subagents"]}
        self.assertEqual(statuses["subagent-1"], "running")
        self.assertEqual(statuses["subagent-2"], "accepted")
        run(backends.muse_sweep(muse, SID))
        self.assertEqual(muse.held(), set())

    def test_status_and_resolution_agree_after_the_sweep(self):
        # A child the roster shows open is one a send or a cancel reaches; else the roster shows it ended. The
        # deferred child left from the stopped host, which status listed while send and cancel said target_missing,
        # now reads closed.
        muse = self.full_pool_then_restart()
        run(backends.muse_sweep(muse, SID))
        for row in run(muse.call("subagent/list", {"sessionId": SID}))["subagents"]:
            if row["controlStatus"] not in backends.MUSE_ENDED:
                self.assertTrue(muse.resolves(row["subagentId"]), row)
        self.assertEqual(muse.control("subagent-2"), "closed")

    def test_a_listed_deferred_child_left_by_a_stopped_host_resolves_or_is_not_listed(self):
        # Aurora's subagent-4 of 15:18: a deferred spawn (accepted, never bound) of a host that then stopped, which
        # Muse's recovery scan never reaches. Before the sweep status lists it open while nothing can reach it; after
        # it, a close reaches it, and status shows it closed.
        muse = FakeMuse(cap=2)
        self.assertTrue(muse.spawn("subagent-4", bound=False))
        muse.crash()
        muse.start()
        self.assertEqual(muse.foldable(), [])
        listed = run(muse.call("subagent/list", {"sessionId": SID}))["subagents"]
        self.assertEqual([(r["subagentId"], r["controlStatus"]) for r in listed], [("subagent-4", "accepted")])
        self.assertFalse(muse.resolves("subagent-4"))
        self.assertEqual(run(backends.muse_sweep(muse, SID)), ["subagent-4"])
        listed = run(muse.call("subagent/list", {"sessionId": SID}))["subagents"]
        self.assertEqual([(r["subagentId"], r["controlStatus"]) for r in listed], [("subagent-4", "closed")])
        self.assertEqual(muse.held(), set())

    def test_a_row_folded_after_the_list_is_closed_on_its_notice(self):
        muse = FakeMuse(cap=1)
        self.assertTrue(muse.spawn("subagent-1", bound=True))
        muse.crash()
        muse.start()
        muse.fold("subagent-1")
        method, params = muse.notes.pop(0)
        self.assertTrue(run(backends.muse_recovered(muse, SID, method, params)))
        self.assertEqual(muse.roster["subagent-1"], "closed")
        self.assertTrue(muse.spawn("subagent-2", bound=True))

    def test_other_notifications_close_nothing(self):
        muse = FakeMuse(cap=1)
        self.assertTrue(muse.spawn("subagent-1", bound=True))
        for method, item in [
            ("item/updated", {"kind": "subagent", "subagentId": "subagent-1", "controlStatus": "running"}),
            ("item/updated", {"kind": "subagent", "subagentId": "subagent-1", "controlStatus": "resultReady"}),
            ("item/updated", {"kind": "agentMessage", "subagentId": "subagent-1", "controlStatus": "recoveryPending"}),
            ("item/updated", {"kind": "subagent", "controlStatus": "recoveryPending"}),
            ("turn/completed", {"kind": "subagent", "subagentId": "subagent-1", "controlStatus": "recoveryPending"}),
        ]:
            self.assertFalse(run(backends.muse_recovered(muse, SID, method, {"sessionId": SID, "item": item})))
        self.assertEqual(muse.roster["subagent-1"], "live")

    def test_an_unknown_status_is_closed(self):
        # Muse's SubagentControlStatus is open: a status this driver does not know holds a slot until shown ended.
        muse = FakeMuse(cap=1)
        muse.control = lambda k: "manualReconciliation"
        self.assertTrue(muse.spawn("subagent-1", bound=True))
        muse.crash()
        muse.start()
        self.assertEqual(run(backends.muse_sweep(muse, SID)), ["subagent-1"])


class Refusals(unittest.TestCase):
    """A refusal is said with its cause and never fails the AI's turn."""

    def test_a_refused_list_is_logged_and_the_turn_goes_on(self):
        muse = Refusing(1, "subagent/list")
        with self.assertLogs(level="WARNING") as logs:
            self.assertEqual(run(backends.muse_sweep(muse, SID)), [])
        self.assertIn("could not read the sub-agent roster", logs.output[0])
        self.assertIn("agent_tree_reconciliation_in_progress", logs.output[0])

    def test_a_refused_close_is_logged_and_the_rest_are_closed(self):
        muse = FakeMuse(cap=2)
        muse.spawn("subagent-1", bound=True)
        muse.spawn("subagent-2", bound=True)
        muse.crash()
        muse.start()
        real = muse.call

        async def call(method, params, **kw):
            if method == "subagent/close" and params["subagentId"] == "subagent-1":
                raise backends.Failure("muse: subagent/close: tree_not_ready")
            return await real(method, params, **kw)
        muse.call = call
        with self.assertLogs(level="WARNING") as logs:
            self.assertEqual(run(backends.muse_sweep(muse, SID)), ["subagent-2"])
        self.assertTrue(any("subagent-1" in line and "tree_not_ready" in line for line in logs.output), logs.output)

    def test_a_malformed_roster_is_logged(self):
        muse = FakeMuse(cap=1)

        async def call(method, params, **kw):
            return {}
        muse.call = call
        with self.assertLogs(level="WARNING") as logs:
            self.assertEqual(run(backends.muse_sweep(muse, SID)), [])
        self.assertIn("not a list of sub-agents", logs.output[0])


class RosterWalk(unittest.TestCase):
    """muse_roster_walk.py, the trace models/MuseRosterTrace.tla checks (tlc_rpc_muse_roster_trace_*), is a pure
    function of its arguments, reaches every step the model's invariants are about, and each planted fault changes
    the trace."""

    def walk(self, seed, faulty=None):
        walk = Walk(seed, 600, faulty)
        walk.main()
        return walk.records

    def test_the_same_seed_writes_the_same_trace(self):
        self.assertEqual(self.walk(1), self.walk(1))

    def test_the_seeds_reach_every_step(self):
        kinds = {}
        for seed in (1, 2, 3):
            for r in self.walk(seed):
                kinds[r["op"]] = kinds.get(r["op"], 0) + 1
        for op in ("spawn", "reject", "finish", "cancel", "crash", "start", "fold", "sweep-close", "sweep-done"):
            self.assertGreater(kinds.get(op, 0), 0, (op, kinds))
        # Every start of a correct walk is followed by its sweep's end, with no open row left.
        for seed in (1, 2, 3):
            for r in self.walk(seed):
                if r["op"] == "sweep-done":
                    self.assertEqual(r["listed"], [], r)
                    self.assertEqual({k for k, s in r["roster"].items() if s in ("live", "pending")}, set(r["alive"]))

    def test_each_fault_changes_the_trace_and_leaves_the_driver_as_it_was(self):
        good = self.walk(1)
        for fault in FAULTS:
            self.assertNotEqual(self.walk(1, fault), good, fault)
        self.assertEqual(backends.MUSE_ENDED, {"resultReady", "closed"})
        # The driver before: the pool fills with rows of stopped hosts, and the AI's spawns are refused.
        refused = [r for r in self.walk(1, "no-sweep") if r["op"] == "reject"]
        self.assertGreater(len(refused), 100)


if __name__ == "__main__":
    unittest.main()
