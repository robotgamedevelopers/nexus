"""Children on any of the AI's models, at any effort it chooses, medium by default (the owner, 2026-12-18).

What nexus writes and says for each rpc harness: the shared types (worker_types), Codex's default child effort and
line, Grok's worker types by effort (one model: Grok 4.7) and its batch's per-task effort, Muse's room agents per model
and effort, and the /agents effort each reports. No process, socket, network or clock: files in a temporary directory
and a scripted worker over stand-in pipes."""

import asyncio
import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import backends, driver, grok_account, grok_batch, muse_account, worker_types
from nexus_rpc.project_tools import COMMAND, permission
from test_grok_worker_turn import ScriptedWorker
import test_harness_tools

# The accounts' catalogs as read on 2026-12-18 (catalogs/accounts/grok-main/grok.json, muse-main/muse.json).
GROK = {"order": ["grok-4.7", "grok-4.7-build-fast", "grok-4.6", "grok-4.5"],
        "models": {"grok-4.7": ["xhigh", "high", "medium", "low"], "grok-4.7-build-fast": [], "grok-4.6": [],
                   "grok-4.5": []},
        "default_efforts": {"grok-4.7": "medium"}}
_ALL = ["minimal", "low", "medium", "high", "xhigh", "max"]
MUSE = {"order": ["muse-wonder-1.0", "muse-wonder-full-1.0", "muse-ember-1.1", "muse-ember-1.0", "muse-spark-1.3",
                  "muse-spark-1.2"],
        "models": {"muse-wonder-1.0": _ALL, "muse-wonder-full-1.0": _ALL, "muse-ember-1.1": _ALL,
                   "muse-ember-1.0": _ALL, "muse-spark-1.3": _ALL, "muse-spark-1.2": _ALL[:-1]},
        "default_efforts": {"muse-wonder-1.0": "max", "muse-spark-1.2": "xhigh"}}


class SharedTypes(unittest.TestCase):
    def test_a_type_per_model_and_effort_plain_names_at_medium(self):
        types = worker_types.worker_types(MUSE)
        self.assertEqual(types["muse-ember-1-1"], ("muse-ember-1.1", "medium"))
        self.assertEqual(types["muse-ember-1-1-max"], ("muse-ember-1.1", "max"))
        self.assertEqual(types["muse-wonder-1-0"], ("muse-wonder-1.0", "medium"))     # medium over its default max
        self.assertNotIn("muse-spark-1-2-max", types)
        self.assertEqual(len(types), 6 * 5 + 5 + 6)
        # With a prefix, as a harness that names its worker types so would use it.
        self.assertEqual(worker_types.worker_types(MUSE, "nexus-worker-")["nexus-worker-muse-spark-1-3-low"],
                         ("muse-spark-1.3", "low"))

    def test_no_medium_takes_the_default_then_the_first_and_unsafe_ids_are_never_written(self):
        odd = worker_types.worker_types({
            "order": ["m-3.8", "solo", "../evil", "x", "bare"],
            "models": {"m-3.8": ["low", "high"], "solo": ["xhigh"], "../evil": ["low"], "x": ["lo w"], "bare": []},
            "default_efforts": {"m-3.8": "high"}})
        self.assertEqual(odd, {"m-3-8-low": ("m-3.8", "low"), "m-3-8-high": ("m-3.8", "high"),
                               "m-3-8": ("m-3.8", "high"), "solo-xhigh": ("solo", "xhigh"), "solo": ("solo", "xhigh"),
                               "x": ("x", ""), "bare": ("bare", "")})
        for nothing in (None, {}, {"models": "no"}, {"models": {"a": "low"}}):
            self.assertEqual(worker_types.worker_types(nothing), {})

    def test_effort_types_and_model_efforts(self):
        self.assertEqual(worker_types.model_efforts(GROK), ["xhigh", "high", "medium", "low"])
        self.assertEqual(worker_types.model_efforts(GROK, "grok-4.6"), ["xhigh", "high", "medium", "low"])
        self.assertEqual(worker_types.effort_types(["xhigh", "high", "medium", "low"], "w"),
                         {"w": "medium", "w-xhigh": "xhigh", "w-high": "high", "w-medium": "medium", "w-low": "low"})
        self.assertEqual(worker_types.effort_types([], "w"), {"w": "medium"})
        self.assertEqual(worker_types.effort_types(["high", "Bad"], "w"), {"w": "high", "w-high": "high"})

    def test_the_account_catalog_is_read_from_the_cache(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {"NEXUS_CATALOG_DIR": tmp}):
            self.assertIsNone(worker_types.account_catalog("muse", "muse-main"))
            path = Path(tmp) / "accounts" / "muse-main" / "muse.json"
            path.parent.mkdir(parents=True)
            path.write_text(json.dumps(MUSE))
            self.assertEqual(worker_types.account_catalog("muse", "muse-main")["order"], MUSE["order"])
            self.assertIsNone(worker_types.account_catalog("muse", "../x"))
            self.assertIsNone(worker_types.account_catalog("muse", None))

    def test_the_shared_words(self):
        said = worker_types.child_choice()
        self.assertIn("any model you have", said)
        self.assertIn("any effort you choose", said)
        self.assertIn("medium effort", said)
        self.assertNotIn("\n", said)


class Codex(unittest.TestCase):
    def test_codex_is_told_and_spawn_agent_defaults_to_medium(self):
        line = driver.codex_child_line()
        self.assertTrue(line.startswith("\n" + worker_types.child_choice()))
        self.assertIn("spawn_agent takes model and reasoning_effort", line)
        from nexus_rpc import codex_account
        self.assertIn('agents.default_subagent_reasoning_effort="medium"', codex_account.admin_settings())


class Grok(unittest.TestCase):
    def test_the_worker_types_by_effort_are_written_and_the_gone_removed(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp) / "account"
            home.mkdir(mode=0o700)
            agents = home / ".grok/agents"
            grok_account._prepare(home, bus=True, workers=grok_account.worker_efforts(GROK))
            self.assertEqual(sorted(p.name for p in agents.iterdir()),
                             ["nexus-worker-high.md", "nexus-worker-low.md", "nexus-worker-medium.md",
                              "nexus-worker-xhigh.md", "nexus-worker.md"])
            plain = (agents / "nexus-worker.md").read_text()
            high = (agents / "nexus-worker-high.md").read_text()
            # The front matter field Grok 1.0.88's AgentDefinition takes; the plain type runs at medium.
            self.assertIn("\neffort: medium\n", plain)
            self.assertIn("\nname: nexus-worker-high\n", high)
            self.assertIn("\neffort: high\n", high)
            # The same tools as nexus-worker: only the name, description and effort differ.
            strip = lambda text: [l for l in text.splitlines() if not l.startswith(("name:", "description:", "effort:"))]
            self.assertEqual(strip(high), strip(plain))
            self.assertEqual((agents / "nexus-worker-high.md").stat().st_mode & 0o777, 0o600)
            # A login or a batch worker's start keeps them; a catalog without xhigh removes that one only.
            grok_account._prepare(home)
            self.assertTrue((agents / "nexus-worker-xhigh.md").is_file())
            (agents / "someone-else.md").write_text("kept")
            grok_account._prepare(home, workers=grok_account.worker_efforts(
                {"order": ["grok-4.7"], "models": {"grok-4.7": ["high", "medium", "low"]}}))
            self.assertEqual(sorted(p.name for p in agents.iterdir()),
                             ["nexus-worker-high.md", "nexus-worker-low.md", "nexus-worker-medium.md",
                              "nexus-worker.md", "someone-else.md"])

    def test_every_worker_type_may_be_spawned_and_no_other(self):
        allowed = {"outcome": "selected", "optionId": "allow-once"}
        rejected = {"outcome": "selected", "optionId": "reject-once"}
        for kind in ("nexus-worker", "nexus-worker-high", "nexus-worker-low", "nexus-worker-xhigh"):
            self.assertEqual(permission(test_harness_tools.GrokPermission.grok_task("s", kind), "s", {COMMAND}), allowed, kind)
        for kind in ("general-purpose", "nexus-worker-", "nexus-worker-HIGH", "nexus-worker-a-b", "nexus-workers"):
            self.assertEqual(permission(test_harness_tools.GrokPermission.grok_task("s", kind), "s", {COMMAND}), rejected, kind)

    def test_grok_is_told_its_efforts(self):
        line = grok_account.child_line(GROK)
        self.assertIn(worker_types.child_choice(), line)
        self.assertIn("nexus-worker runs at medium, nexus-worker-<effort> (xhigh, high, low) at that effort", line)
        self.assertIn("nexus_child_batch task takes an effort", line)
        self.assertIn("nexus-worker-<effort> at that effort", grok_account.child_line(None))

    def test_agents_shows_the_effort_of_the_type_each_child_was_spawned_as(self):
        agents = backends.GrokAgents("root")
        for child, kind in (("a", "nexus-worker"), ("b", "nexus-worker-xhigh"), ("c", None)):
            update = {"sessionUpdate": "subagent_spawned", "subagent_id": child, "description": child, "model": "grok-4.7"}
            if kind:
                update["subagent_type"] = kind
            agents.update(agents.METHOD, {"sessionId": "root", "update": update})
        self.assertEqual(agents.runs(), [("grok-4.7", "medium"), ("grok-4.7", "xhigh"), ("grok-4.7", "")])
        agents.update(agents.METHOD, {"sessionId": "root", "update": {"sessionUpdate": "subagent_finished",
                                                                       "subagent_id": "b"}})
        self.assertEqual(agents.runs(), [("grok-4.7", "medium"), ("grok-4.7", "")])


class GrokBatchEffort(unittest.IsolatedAsyncioTestCase):
    async def run_task(self, task):
        worker = ScriptedWorker([([], "end_turn")])

        async def spawn(*argv, **kw):
            return worker

        with (mock.patch.object(grok_account, "worker_command", lambda *a, **k: ["grok-worker"]),
              mock.patch.object(grok_batch, "process_env", lambda *a: {}),
              mock.patch.object(grok_batch, "walled", lambda cmd, env: cmd),
              mock.patch.object(asyncio, "create_subprocess_exec", spawn)):
            await grok_batch._run_grok_worker_acp(
                task, binary="grok", home=Path("/tmp/nexus-test-home"), cwd="/tmp/nexus-test-work",
                project_socket=None, served_tools=set(), model=None, timeout_seconds=30)
        return [m["params"] for m in worker.sent if m.get("method") == "session/set_config_option"]

    async def test_a_tasks_effort_is_set_on_its_worker_and_none_leaves_its_types(self):
        task = grok_batch.BatchTask(id="t1", batch_id="b1", label="t1", prompt="work", effort="high")
        self.assertEqual(await self.run_task(task),
                         [{"sessionId": "child-1", "configId": "reasoning_effort", "value": "high"}])
        plain = grok_batch.BatchTask(id="t2", batch_id="b1", label="t2", prompt="work")
        self.assertEqual(await self.run_task(plain), [])

    def test_submit_takes_an_effort_refuses_a_bad_one_and_the_ledger_keeps_it(self):
        state = grok_batch.GrokBatchState(clock=lambda: 100.0)
        _, tasks, _ = state.submit([{"id": "a", "prompt": "x", "effort": "high"}, {"id": "b", "prompt": "x"},
                                    {"id": "c", "prompt": "x", "effort": "Very High"}])
        self.assertEqual([(t.id, t.effort, t.state) for t in tasks],
                         [("a", "high", "working"), ("b", "", "working"), ("c", "", "refused")])
        self.assertIn("not an effort level", tasks[2].reason)
        # /agents: the batch's children at their effort, medium when the task named none.
        self.assertEqual(state.active_runs(), [("", "high"), ("", "medium")])
        record = json.loads(json.dumps(state.to_record("conv")))
        self.assertEqual([t.get("effort") for t in record["tasks"]], ["high", "", ""])
        again = grok_batch.GrokBatchState(clock=lambda: 200.0)
        again.restore(grok_batch._checked(record, "conv"))
        self.assertEqual(again.tasks["a"].effort, "high")
        # A ledger written before the effort was kept still reads.
        for item in record["tasks"]:
            item.pop("effort")
        grok_batch._checked(record, "conv")


class Muse(unittest.TestCase):
    def test_the_room_has_a_type_per_model_and_effort_and_loses_the_gone(self):
        with tempfile.TemporaryDirectory() as tmp:
            room = Path(tmp) / "room"
            room.mkdir(mode=0o700)
            agents = room / ".agents/agents"
            muse_account._sync_room_agents(room, enabled=True, catalog=MUSE)
            names = {p.name for p in agents.iterdir()}
            self.assertEqual(len(names), 3 + 41)
            for fixed in ("general-purpose.md", "spark.md", "wonder.md"):
                self.assertIn(fixed, names)
            text = (agents / "muse-ember-1-1.md").read_text()
            self.assertIn("name: muse-ember-1-1\nd", text)
            self.assertIn("\nmodel: muse-ember-1.1\neffort: medium\n---\n", text)
            self.assertIn("\nmodel: muse-spark-1.2\neffort: xhigh\n", (agents / "muse-spark-1-2-xhigh.md").read_text())
            self.assertIn(muse_account.CHILD_TOOLS_NOTE, text)
            # A model gone from the catalog loses its types; the fixed roles stay; no catalog keeps what is there.
            muse_account._sync_room_agents(room, enabled=True, catalog={"order": ["muse-spark-1.3"],
                                                                        "models": {"muse-spark-1.3": ["medium"]}})
            self.assertEqual(sorted(p.name for p in agents.iterdir()),
                             ["general-purpose.md", "muse-spark-1-3-medium.md", "muse-spark-1-3.md", "spark.md",
                              "wonder.md"])
            muse_account._sync_room_agents(room, enabled=True)
            self.assertTrue((agents / "muse-spark-1-3-medium.md").is_file())
            # Without the served tools the room has no agents at all.
            muse_account._sync_room_agents(room, enabled=False)
            self.assertEqual(list(agents.iterdir()), [])

    def test_a_model_with_no_effort_levels_names_none(self):
        text = muse_account._agent_definition("plain", "plain-1", "", "d")
        self.assertIn("\nmodel: plain-1\n---\n", text)
        self.assertNotIn("effort:", text)

    def test_muse_is_told_the_types_its_account_offers(self):
        said = muse_account.subagent_instructions(MUSE)
        self.assertIn("Or name a model as the agent type, at medium: muse-wonder-1-0, muse-wonder-full-1-0,", said)
        self.assertIn("add -<effort> (minimal, low, high, xhigh, max)", said)
        self.assertIn(worker_types.child_choice(), said)
        self.assertTrue(said.endswith("\n" + muse_account.CHILD_TOOLS_NOTE))
        self.assertNotIn("Or name a model", muse_account.subagent_instructions())

    def test_agents_shows_a_typed_childs_model_and_effort(self):
        muse = backends.MuseAgents(model="muse-wonder-1.0", effort="max", role_models=muse_account.subagent_roles(MUSE))
        muse.update("item/started", {"item": {"kind": "subagent", "itemId": "i1", "agentPath": "main/muse-ember-1-1-high/1",
                                              "status": "inProgress", "controlStatus": "running"}})
        muse.update("item/started", {"item": {"kind": "subagent", "itemId": "i2", "role": "muse-spark-1-2",
                                              "agentPath": "main/muse-spark-1-2/2", "status": "inProgress"}})
        muse.update("item/started", {"item": {"kind": "subagent", "itemId": "i3", "agentPath": "main/general-purpose/3",
                                              "status": "inProgress"}})
        self.assertEqual(muse.runs(), [("muse-ember-1.1", "high"), ("muse-spark-1.2", "medium"),
                                       ("muse-spark-1.3", "medium")])


if __name__ == "__main__":
    unittest.main()
