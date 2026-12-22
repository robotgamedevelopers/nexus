"""A Codex turn that does not complete is told by its cause, and the background work it leaves is told as its machines
say it at the next turn's start (Stella, 2026-12-18: 29 turns told only "Codex did not complete the turn", each OpenAI's
cybersecurity check refusing it, codex_error_info cyber_policy in Codex's rollout, Codex and the driver both exiting 0;
and nexus_ssh job b85014ae26cc383e on amd-1 told "unknown to nexus" after the failed turn while a wait on it returned
exit 0). No real time, socket, process or network: Codex's app server is a scripted event stream, the machine's jobs
a dictionary, the ledger a list."""
import asyncio
import contextlib
import tempfile
import unittest
from collections import deque
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from nexus_rpc import backends, broker_tools, bus_tool, driver

SID, TID, TID2 = "thread-1", "turn-1", "turn-2"
JOB, HOST, OWN = "b85014ae26cc383e", "amd-1", "own-3780"
CYBER = {"message": "This content was flagged for possible cybersecurity risk. If this seems wrong, try rephrasing "
                    "your request.", "codexErrorInfo": "cyberPolicy"}


def codex(*events):
    """Codex's app server as the driver reads it: its events in order (rpc.event)."""
    queue = list(events)

    async def event():
        return queue.pop(0)
    return SimpleNamespace(event=event, interrupt=None)


def turn():
    return SimpleNamespace(sid=SID, steering=mock.AsyncMock(), steered_end=mock.AsyncMock(), block=mock.Mock(),
                           results={}, harness="codex")


def item(tid, kind, **fields):
    return ("item/completed", {"threadId": SID, "turnId": tid, "item": {"type": kind, **fields}})


def completed(tid, status, error=None):
    return ("turn/completed", {"threadId": SID, "turn": {"id": tid, "status": status, "error": error, "items": []}})


async def run_turn(rpc, t, tid):
    with mock.patch.object(backends, "codex_background"), mock.patch.object(backends, "codex_compaction"):
        await backends.codex_turn(rpc, t, tid)


class Machine:
    """One machine's nexus_ssh jobs (JOB_SCRIPT's ~/.nexus-jobs): what started, what each wait asked."""

    def __init__(self):
        self.jobs, self.starts, self.waits = {}, [], []

    def run(self, job, command):
        self.starts.append(job)
        self.jobs[job] = {"state": "running", "code": None, "out": "", "command": command}

    def finish(self, job, code, out):
        self.jobs[job].update(state="exit", code=str(code), out=out)

    async def state_of(self, host, job):
        self.waits.append((host, job))
        if host != HOST:
            return None
        j = self.jobs.get(job)
        if j is None:
            return "unknown", None
        return (j["state"], j["code"]) if j["state"] == "exit" else ("running", None)


class Ledger:
    """The server's ledger of declarations (nexus_own), as the driver asks it."""

    def __init__(self):
        self.held, self.released = {}, []

    def declare(self, own, what):
        self.held[own] = what

    async def __call__(self, name, args):
        assert name == bus_tool.OWN and args["action"] == "release", args
        if self.held.pop(args["id"], None) is None:
            return {"isError": True, "content": [{"type": "text", "text": f"No {args['id']}."}]}
        self.released.append(args["id"])
        return {"isError": False, "content": [{"type": "text", "text": f"Released {args['id']}."}]}

    def summary_line(self, own):
        # src/sync/ledger.cpp, "What you left running:", for a declaration with a how-to-stop line and no until.
        host, job = HOST, JOB
        return (f"- {own}: {self.held[own]} (declared 2026-12-18T13:12:30Z). To stop: nexus_ssh action wait, host "
                f"{host}, job {job}. {broker_tools.UNSEEN}")


class IncompleteCause(unittest.TestCase):
    def fails(self, *events):
        with self.assertRaises(backends.Failure) as caught:
            asyncio.run(run_turn(codex(*events), turn(), TID))
        return caught.exception

    def test_a_policy_refusal_names_itself_its_code_its_words_and_the_last_event(self):
        failure = self.fails(item(TID, "mcpToolCall", tool="nexus_ssh"), completed(TID, "failed", CYBER))
        cause = str(failure)
        self.assertTrue(cause.startswith("Codex did not complete the turn: status failed; "), cause)
        self.assertIn("OpenAI's cybersecurity check refused it (Codex error cyberPolicy)", cause)
        self.assertIn("flagged for possible cybersecurity risk", cause)
        self.assertIn("its last event before the end: item/completed (mcpToolCall)", cause)
        self.assertEqual(failure.code, "harness")   # recovered as any failed turn: a later try can pass (13:14Z)
        self.assertEqual(failure.fix, backends.CYBER_POLICY_FIX)
        # The server's message table still reads it as the harness's turn not completing.
        self.assertIn("did not complete the turn", cause.lower())

    def test_the_rollout_spelling_and_the_error_event_are_read_too(self):
        error = {"message": "flagged", "codex_error_info": "cyber_policy"}
        cause = str(self.fails(("error", {"threadId": SID, "turnId": TID, "willRetry": False, "error": error}),
                               completed(TID, "failed")))
        self.assertIn("Codex error cyber_policy", cause)
        self.assertIn("its last event before the end: error", cause)

    def test_other_errors_are_named_by_their_code_and_redacted(self):
        error = {"message": "upstream said token sk-" + "a" * 40 + " to ops@example.com",
                 "codexErrorInfo": {"responseStreamDisconnected": {"httpStatusCode": None}}}
        failure = self.fails(completed(TID, "failed", error))
        cause = str(failure)
        self.assertIn("Codex error responseStreamDisconnected", cause)
        self.assertNotIn("a" * 24, cause)
        self.assertNotIn("ops@example.com", cause)
        self.assertIn("no event of the turn came before its end", cause)
        self.assertIsNone(failure.fix)

    def test_an_interruption_nexus_did_not_ask_for_is_said_so(self):
        cause = str(self.fails(item(TID, "agentMessage", text="working"), completed(TID, "interrupted")))
        self.assertIn("status interrupted", cause)
        self.assertIn("interrupted by Codex, not by nexus", cause)

    def test_a_long_message_is_cut(self):
        cause = str(self.fails(completed(TID, "failed", {"message": "word " * 400})))
        self.assertLess(len(cause), 400)
        self.assertIn("\u2026", cause)


class HarnessEnded(unittest.TestCase):
    """A harness that closed its RPC stream: how it ended, never only that it did."""

    def said(self, returncode, lines, last="item/completed"):
        proc = SimpleNamespace(returncode=returncode, wait=mock.AsyncMock())
        tail = SimpleNamespace(lines=lines, settled=mock.AsyncMock())
        return asyncio.run(driver.harness_ended(proc, SimpleNamespace(last_method=last, tail=tail)))

    def test_signal_exit_status_last_event_and_a_redacted_stderr_tail(self):
        said = self.said(-9, ["", "starting", "Error: refresh token " + "Z" * 30 + " rejected", "bye"])
        self.assertIn("it was ended by signal 9", said)
        self.assertIn("its last event was item/completed", said)
        self.assertIn('its stderr ends "starting | Error: refresh token [redacted] rejected | bye"', said)
        self.assertNotIn("Z" * 24, said)
        self.assertIn("it exited with status 3", self.said(3, []))

    def test_a_long_tail_keeps_its_end(self):
        said = self.said(1, ["x" * 10 + " " + "y " * 300 + "the end"])
        self.assertTrue(said.endswith('the end"'), said)
        self.assertLess(len(said), driver.STDERR_SAID + 80)

    def test_nothing_known_is_nothing_said(self):
        self.assertEqual(asyncio.run(driver.harness_ended(None, None)), "")


class InterruptedDuringAFleetJob(unittest.TestCase):
    """Stella's case end to end at the driver: a turn interrupted while a job runs on amd-1, the summary of the next
    turn, the job's result taken without starting it again, and the next turn answered."""

    def test_resume_once_retrieves_the_result_without_a_second_job_and_the_next_turn_answers(self):
        machine, ledger = Machine(), Ledger()
        # Turn 1: the AI starts the job (nexus_ssh run, which declares it), then Codex's turn fails.
        machine.run(JOB, "npm test")
        ledger.declare(OWN, f"nexus_ssh job {JOB} on {HOST}: npm test")
        with self.assertRaises(backends.Failure) as caught:
            asyncio.run(run_turn(codex(item(TID, "mcpToolCall", tool="nexus_ssh"), completed(TID, "failed", CYBER)),
                                 turn(), TID))
        self.assertIn("cyberPolicy", str(caught.exception))
        # The job finishes on its machine while no turn runs.
        machine.finish(JOB, 0, "PASS 4 of 4")
        # Turn 2: the server's return summary names the declaration as unknown; the driver asks the machine first.
        prompt = ("[nexus: since you were last here]\nWhat you left running:\n" + ledger.summary_line(OWN)
                  + "\n- own-9: Inky benchmark on the mini (declared 2026-12-18T12:00:00Z). To stop: not given. "
                  + broker_tools.UNSEEN + "\n\nGo on.")
        told = asyncio.run(broker_tools.reconcile_summary(prompt, ledger, machine.state_of))
        self.assertIn(f"Its state now, asked of {HOST} as this turn began: exited with status 0; nexus released "
                      f"{OWN}. nexus_ssh action wait, host {HOST}, job {JOB} gives its output; do not start it again",
                      told)
        # The person's own declaration is left as the server said it; nothing else changed.
        self.assertIn("own-9: Inky benchmark on the mini (declared 2026-12-18T12:00:00Z). To stop: not given. "
                      + broker_tools.UNSEEN, told)
        self.assertTrue(told.endswith("\n\nGo on."))
        self.assertEqual(ledger.released, [OWN])
        self.assertEqual(machine.waits, [(HOST, JOB)])     # asked once
        # The AI takes the result as the summary says: one more wait, and still the one job started.
        state = asyncio.run(machine.state_of(HOST, JOB))
        self.assertEqual((state, machine.jobs[JOB]["out"]), (("exit", "0"), "PASS 4 of 4"))
        self.assertEqual(machine.starts, [JOB])
        # The turn answers: no failure, so the driver writes no error and its done is ok (the server's red goes
        # when a turn opens and stays gone when it answers: tests/server/supervisor_test.cpp red_clears_on_answer).
        t = turn()
        asyncio.run(run_turn(codex(item(TID2, "agentMessage", text="All four passed."), completed(TID2, "completed")),
                             t, TID2))
        t.block.assert_called_once_with("All four passed.")

    def test_a_running_job_an_unknown_one_and_an_unreached_machine(self):
        machine, ledger = Machine(), Ledger()
        other = "c0ffee00c0ffee00"
        machine.run(JOB, "sleep")
        ledger.declare(OWN, f"nexus_ssh job {JOB} on {HOST}: sleep")
        ledger.declare("own-2", f"nexus_ssh job {other} on {HOST}: ls")
        lines = [ledger.summary_line(OWN),
                 f"- own-2: nexus_ssh job {other} on {HOST}: ls (declared 2026-12-18T13:00:00Z). To stop: x. "
                 + broker_tools.UNSEEN,
                 f"- own-3: nexus_ssh job {other} on vision: ls (declared 2026-12-18T13:00:00Z). To stop: x. "
                 + broker_tools.UNSEEN,
                 f"- own-4: nexus_ssh job {JOB} on vision (declared 2026-12-18T13:00:00Z). To stop: x. "
                 + broker_tools.UNSEEN]
        told = asyncio.run(broker_tools.reconcile_summary("\n".join(lines), ledger, machine.state_of)).split("\n")
        self.assertIn("still running there. Wait for it with nexus_ssh action wait", told[0])
        # Unknown to the machine: released, as the sweep releases it (asked again it is refused the same way for ever).
        self.assertIn(f"{HOST} has no record of it (it was collected more than a day ago, or it ran as another login "
                      "than you reach the machine as now); nexus released own-2; check before starting it again", told[1])
        self.assertIn(broker_tools.UNSEEN + " (vision did not answer when nexus asked as this turn began)", told[2])
        self.assertIn(broker_tools.UNSEEN + " (vision did not answer when nexus asked as this turn began)", told[3])
        self.assertEqual(ledger.released, ["own-2"])
        self.assertEqual(machine.starts, [JOB])
        # vision was asked once: its second job was not asked of a machine that did not answer.
        self.assertEqual([w for w in machine.waits if w[0] == "vision"], [("vision", other)])

    def test_a_prompt_with_no_unseen_job_is_given_as_it_came(self):
        async def never(host, job):
            raise AssertionError("asked")
        for prompt in ("hello", "What you left running:\n- own-1: a benchmark. " + broker_tools.UNSEEN):
            self.assertIs(asyncio.run(broker_tools.reconcile_summary(prompt, Ledger(), never)), prompt)


class TurnStartReconciles(unittest.TestCase):
    """Turn.reconcile_jobs: the turn's prompt replaced before it is given, with the turn's broker binding; never a
    failure of the turn."""

    def make(self, prompt):
        t = driver.Turn.__new__(driver.Turn)
        t.prompt, t.ledger_ask, t.harness, t.number = prompt, True, "codex", 2
        t.ask_ledger = mock.AsyncMock(return_value={"isError": False, "content": [{"type": "text", "text": "ok"}]})
        return t

    def test_the_prompt_is_replaced_and_a_failure_leaves_it(self):
        line = (f"- {OWN}: nexus_ssh job {JOB} on {HOST}: x (declared 2026-12-18T13:12:30Z). To stop: y. "
                + broker_tools.UNSEEN)
        t = self.make(line)
        with mock.patch.object(broker_tools, "job_state", mock.AsyncMock(return_value=("exit", "0"))) as asked:
            asyncio.run(t.reconcile_jobs({"ai": "stella", "home": "/h", "registry": None}))
        asked.assert_awaited_once_with(HOST, JOB, ai="stella", home="/h", registry=None)
        self.assertIn("exited with status 0", t.prompt)
        t.ask_ledger.assert_awaited_once_with(bus_tool.OWN, {"action": "release", "id": OWN}, used=False)

        t = self.make(line)
        with mock.patch.object(broker_tools, "reconcile_summary", mock.AsyncMock(side_effect=RuntimeError("x"))), \
                mock.patch("sys.stderr"):
            asyncio.run(t.reconcile_jobs({"ai": "stella"}))
        self.assertEqual(t.prompt, line)
        # No broker, or no ledger: nothing asked.
        t = self.make(line)
        t.ledger_ask = False
        asyncio.run(t.reconcile_jobs({"ai": "stella"}))
        self.assertEqual(t.prompt, line)


if __name__ == "__main__":
    unittest.main()


class RefusedTurnKeepsTheHost(unittest.IsolatedAsyncioTestCase):
    """A turn Codex did not complete (a provider's refusal of that one turn, its app server still up) ends with its
    error, and the app server stays, with the sub-agents and background programs it runs, for the next turn on it
    (Stella, 2026-12-18: each of 7 cyber_policy refusals reaped her Codex app server and ~60 workers with it, the server
    logging "no background job it started was still running" as it restarted the driver; models/RpcWake.tla
    TurnRefused, witness WWakeRefusalReaps). Any other failure reaps it as before. No process, socket or real time: the
    host is a stand-in, the turn's prompt raises what codex_turn raises, and reap is recorded."""

    async def run_turn(self, raised, children):
        with tempfile.TemporaryDirectory() as home:
            args = SimpleNamespace(harness="codex", account="codex-main", account_home=Path(home), cwd=home,
                                   resume=None, limit=None, project_root=None, keep_out=[], instructions="",
                                   model=None, effort=None)
            t = driver.Turn(args, "go on", 2)
            proc = SimpleNamespace(returncode=None, pid=4242)
            rpc = SimpleNamespace(events=deque(), tail=None)
            t.host, t.resources = (proc, rpc), contextlib.AsyncExitStack()
            t.children = children
            reaped, lines = [], []

            async def prompt(rpc_, turn_):
                raise raised

            async def reap(proc_, rpc_, **kwargs):
                reaped.append(proc_)
            with mock.patch.dict(backends.PROMPTS, {"codex": prompt}), \
                    mock.patch.object(driver, "reap", reap), \
                    mock.patch.object(driver, "process_env", lambda *a: {}), \
                    mock.patch.object(driver, "emit", lambda kind, **f: lines.append({"kind": kind, **f})), \
                    mock.patch.object(driver.Turn, "kick_job_sweep", lambda self: None), \
                    mock.patch.object(driver.Turn, "emit_meter", lambda self: None):
                fatal = await t.run()
            return t, proc, fatal, reaped, lines

    def refusal(self):
        return backends.codex_incomplete({"status": "failed", "error": CYBER}, None, "item/completed (mcpToolCall)")

    async def test_a_refused_turn_keeps_the_host_and_everything_on_it(self):
        t, proc, fatal, reaped, lines = await self.run_turn(self.refusal(), children=60)
        self.assertFalse(fatal)
        self.assertEqual(reaped, [])
        self.assertIs(t.host[0], proc)          # the next turn runs on this host (serve: turn.renew, PROMPTS)
        self.assertEqual(t.children, 60)        # no zero: its agents and programs run on
        kinds = [line["kind"] for line in lines]
        # The error, then busy before the done: the server reads the turn's end with the kept host already said, so
        # it keeps the driver for its recovery rather than ending it (Supervisor::recover).
        self.assertEqual(kinds[0], "error")
        self.assertIn("Codex did not complete the turn", lines[0]["cause"])
        self.assertLess(kinds.index("busy"), kinds.index("done"))
        self.assertIn({"kind": "busy", "busy": True}, lines)
        self.assertEqual(lines[-1]["kind"], "done")
        self.assertEqual(lines[-1]["outcome"], "error")
        self.assertNotIn({"kind": "child-agents", "count": 0}, [{k: v for k, v in x.items() if k in ("kind", "count")}
                                                                 for x in lines])

    async def test_a_refused_turn_with_nothing_running_reaps_as_before(self):
        t, proc, _, reaped, lines = await self.run_turn(self.refusal(), children=0)
        self.assertEqual(reaped, [proc])
        self.assertIsNone(t.host)
        self.assertNotIn({"kind": "busy", "busy": True}, lines)

    async def test_any_other_failure_reaps_the_host(self):
        for raised in (backends.Failure("Codex did not confirm a ChatGPT account."),
                       backends.Failure("Codex reported that application network permission was revoked.")):
            with self.subTest(str(raised)):
                t, proc, _, reaped, lines = await self.run_turn(raised, children=5)
                self.assertEqual(reaped, [proc])
                self.assertIsNone(t.host)
                self.assertEqual(t.children, 0)
                self.assertEqual(lines[-1]["outcome"], "error")

    def test_only_an_incomplete_turn_is_turn_only(self):
        self.assertTrue(self.refusal().turn_only)
        self.assertFalse(backends.Failure("x").turn_only)
        self.assertFalse(backends.usage_limit().turn_only)
