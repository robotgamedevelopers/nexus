"""An automatic nexus_ssh job declaration is released once its job has finished, whether or not the AI waits on it
(docs/coming-back.md: the session shows waiting "until you release it or the job completes"; 2026-12-09: Emma,
Johnny and Stella held blue by dozens of finished jobs nobody waited on). The driver sweeps the AI's ledger at each
turn's start and after each turn's done (a stopped turn's included), and again every SWEEP_EVERY while any stays held:
a wait of no seconds on each job, and a release of each the machine says exited. A job still running, one the machine
does not know, and one on a machine that cannot be reached stay held: nothing is guessed. models/StopGrey.tla
FinishedReleased. No real time or network: the ledger, the job's state, ssh, the runner and the sleep are seams."""
import asyncio
import tempfile
import unittest
from unittest import mock

from nexus_rpc import broker_tools, bus_tool

J1, J2, J3, J4 = "1111111111111111", "2222222222222222", "3333333333333333", "4444444444444444"

LISTING = (
    "[nexus: your ledger]\nWhat you left running:\n"
    f"- own-1: nexus_ssh job {J1} on space: cat x (declared 2026-12-09T15:00:57Z).\n"
    f"- own-2: nexus_ssh job {J2} on space: sleep 9999 (declared 2026-12-09T15:04:00Z).\n"
    "- own-3: Inky benchmark on macbook (declared 2026-12-09T15:05:00Z).\n"
    f"- own-4: nexus_ssh job {J3} on hetzner1 (declared 2026-12-08T17:38:05Z).\n"
    f"- own-5: nexus_ssh job {J4} on hetzner1: ls (declared 2026-12-08T17:39:05Z).\n"
)


class FakeLedger:
    def __init__(self, listing=LISTING):
        self.listing = listing
        self.released = []

    async def __call__(self, name, args):
        assert name == bus_tool.OWN
        if args["action"] == "list":
            return {"isError": False, "content": [{"type": "text", "text": self.listing}]}
        if args["action"] == "release":
            self.released.append(args["id"])
            return {"isError": False, "content": [{"type": "text", "text": f"Released {args['id']}: x."}]}
        raise AssertionError(args)


class Sweep(unittest.TestCase):
    def sweep(self, states, listing=LISTING):
        ledger = FakeLedger(listing)
        asked = []

        async def ended(host, job):
            asked.append((host, job))
            return states[(host, job)]

        held = asyncio.run(broker_tools.sweep_ssh_jobs(ledger, ended))
        return ledger.released, asked, held

    def test_releases_exactly_the_finished_jobs(self):
        released, asked, held = self.sweep({("space", J1): True, ("space", J2): False,
                                            ("hetzner1", J3): True, ("hetzner1", J4): False})
        self.assertEqual(released, ["own-1", "own-4"])
        self.assertEqual(held, 2)
        # The person's own declaration (not a nexus_ssh job) is never looked at or released.
        self.assertNotIn("own-3", released)
        self.assertEqual(len(asked), 4)

    def test_an_unreached_machine_keeps_its_jobs_held_and_is_asked_once_a_sweep(self):
        released, asked, held = self.sweep({("space", J1): True, ("space", J2): False,
                                            ("hetzner1", J3): None, ("hetzner1", J4): True})
        self.assertEqual(released, ["own-1"])
        self.assertEqual(held, 3)
        self.assertEqual([a for a in asked if a[0] == "hetzner1"], [("hetzner1", J3)])

    def test_a_failing_check_releases_nothing(self):
        ledger = FakeLedger()

        async def ended(host, job):
            raise OSError("no route")

        held = asyncio.run(broker_tools.sweep_ssh_jobs(ledger, ended))
        self.assertEqual(ledger.released, [])
        self.assertEqual(held, 4)

    def test_a_ledger_that_does_not_answer_releases_nothing(self):
        class Refusing(FakeLedger):
            async def __call__(self, name, args):
                return {"isError": True, "content": [{"type": "text", "text": "Ask from a live nexus session."}]}

        async def ended(host, job):
            raise AssertionError("no job is asked of a ledger not read")

        self.assertIsNone(asyncio.run(broker_tools.sweep_ssh_jobs(Refusing(), ended)))

    def test_nothing_held_is_zero(self):
        released, asked, held = self.sweep({}, listing="[nexus: your ledger]\nNothing in flight.\n")
        self.assertEqual((released, asked, held), ([], [], 0))

    def test_bounded_to_the_ledgers_most(self):
        listing = "".join(f"- own-{i}: nexus_ssh job {i:016x} on space (declared x).\n" for i in range(1, 60))
        _, asked, _ = self.sweep({("space", f"{i:016x}"): False for i in range(1, 60)}, listing=listing)
        self.assertEqual(len(asked), broker_tools.SWEEP_MOST)


class JobState(unittest.TestCase):
    """job_ended reads the machine's answer to a wait of no seconds: exited, still running or unknown, or not reached."""

    def ended(self, answer, ssh_error=None):
        seen = []

        async def ssh(arguments, home, cwd, registry, tmp=()):
            if ssh_error:
                raise ssh_error
            seen.append(arguments)
            return ["ssh-fake"], None

        async def runner(argv, cwd, timeout=None):
            return answer

        # A home of its own: the call's folder is never made inside a place the AI writes (broker_tools.workdir).
        with mock.patch("sys.stderr"), tempfile.TemporaryDirectory() as home:
            state = asyncio.run(broker_tools.job_ended("space", J1, ai="emma", home=home, ssh=ssh, runner=runner))
        return state, seen

    def test_exited_is_true_and_the_wait_takes_no_seconds(self):
        state, seen = self.ended((0, f"nexus-job-exit {J1} 0 12\nout\n".encode(), False))
        self.assertIs(state, True)
        self.assertEqual(seen[0]["action"], "wait")
        self.assertEqual(seen[0]["timeoutSeconds"], 0)
        self.assertEqual(seen[0]["job"], J1)

    def test_running_is_false(self):
        self.assertIs(self.ended((0, f"nexus-job-running {J1} 40\n".encode(), False))[0], False)

    def test_unknown_to_the_machine_is_done_with(self):
        # Stella, 2026-12-18: 18 jobs run as nova on intel and vision, asked as stella from 02:33Z: every wait refused
        # as unknown, every sweep, for 16 hours. Asked again it is refused the same way: released, never held.
        self.assertIs(self.ended((0, f"nexus-job-unknown {J1}\n".encode(), False))[0], True)

    def test_not_reached_is_none(self):
        self.assertIsNone(self.ended((255, b"ssh: connect to host space port 22: Operation timed out\n", False))[0])
        self.assertIsNone(self.ended(None, ssh_error=ValueError("space is not a fleet machine"))[0])


class Sweeper(unittest.TestCase):
    """The driver's loop: a sweep at each kick, again every SWEEP_EVERY while any stays held, none once none is."""

    def test_repeats_while_held_and_stops_when_none_is(self):
        rounds = [2, 1, 0]
        sweeps, sleeps = [], []

        async def sweep():
            sweeps.append(1)
            return rounds[len(sweeps) - 1]

        async def sleep(seconds):
            sleeps.append(seconds)

        async def main():
            s = broker_tools.JobSweeper(sweep, sleep=sleep)
            s.kick()
            await s.task
        asyncio.run(main())
        self.assertEqual(len(sweeps), 3)
        self.assertEqual(sleeps, [broker_tools.SWEEP_EVERY] * 2)

    def test_a_ledger_not_read_stops_until_the_next_kick(self):
        sweeps = []

        async def sweep():
            sweeps.append(1)
            return None

        async def sleep(seconds):
            raise AssertionError("no wait after a ledger not read")

        async def main():
            s = broker_tools.JobSweeper(sweep, sleep=sleep, gap=0)
            s.kick()
            await s.task
            s.kick()
            await s.task
        asyncio.run(main())
        self.assertEqual(len(sweeps), 2)

    def test_a_kick_replaces_the_waiting_loop(self):

        async def main():
            started = []
            parked = asyncio.Event()

            async def sweep():
                started.append(1)
                return 1

            async def sleep(seconds):
                parked.set()
                await asyncio.Event().wait()     # never wakes: only a kick moves it on

            s = broker_tools.JobSweeper(sweep, sleep=sleep, gap=0)
            s.kick()
            await parked.wait()
            first = s.task
            parked.clear()
            s.kick()
            await parked.wait()
            self.assertTrue(first.cancelled() or first.done())
            self.assertEqual(len(started), 2)
            s.close()
        asyncio.run(main())


class Backoff(unittest.TestCase):
    """The loop backs off while nothing it asks is released, and a kick soon after a sweep waits out SWEEP_GAP (Stella,
    2026-12-18: 18 refused waits at every turn's start and done and every ten minutes, 2,579 in all). No real time: the
    clock and the sleep are the test's."""

    def run_loop(self, rounds, kicks=1, gap=60, between=0.0):
        now = [1000.0]
        sweeps, sleeps = [], []

        async def sweep():
            sweeps.append(now[0])
            return rounds[min(len(sweeps), len(rounds)) - 1]

        async def sleep(seconds):
            sleeps.append(seconds)
            now[0] += seconds

        async def main():
            s = broker_tools.JobSweeper(sweep, sleep=sleep, every=600, longest=4800, gap=gap, clock=lambda: now[0])
            for _ in range(kicks):
                s.kick()
                await s.task
                now[0] += between
        asyncio.run(main())
        return sweeps, sleeps

    def test_waits_double_while_nothing_is_released_up_to_the_longest(self):
        _, sleeps = self.run_loop([18, 18, 18, 18, 18, 0])
        self.assertEqual(sleeps, [600, 1200, 2400, 4800, 4800])

    def test_a_release_brings_the_wait_back(self):
        _, sleeps = self.run_loop([5, 5, 4, 4, 0])
        self.assertEqual(sleeps, [600, 1200, 600, 1200])

    def test_a_kick_within_the_gap_waits_it_out_and_one_after_it_does_not(self):
        sweeps, sleeps = self.run_loop([0], kicks=3, between=10)
        self.assertEqual(sleeps, [50, 50])          # each kick 10 s after a sweep began: the rest of the 60 s
        self.assertEqual(sweeps, [1000.0, 1060.0, 1120.0])
        sweeps, sleeps = self.run_loop([0], kicks=2, between=61)
        self.assertEqual((sleeps, sweeps), ([], [1000.0, 1061.0]))

    def test_an_unknown_job_is_released_once_and_never_asked_again(self):
        ledger = FakeLedger(f"- own-1: nexus_ssh job {J1} on intel: x (declared y).\n")
        asked = []

        async def ended(host, job):
            asked.append(job)
            return True     # job_ended: unknown to the machine

        self.assertEqual(asyncio.run(broker_tools.sweep_ssh_jobs(ledger, ended)), 0)
        self.assertEqual((ledger.released, asked), (["own-1"], [J1]))


class DriverKick(unittest.TestCase):
    """Turn.kick_job_sweep: one loop a driver, on its args; asks the ledger as the newest turn, never as a tool call of
    the AI's; does nothing with no broker binding or on a server that takes no ledger asks."""

    def turn(self, args, number, ledger):
        from nexus_rpc.driver import Turn
        t = Turn.__new__(Turn)
        t.args, t.number, t.ledger_ask = args, number, getattr(args, "ledger_ask", False)

        async def ask_ledger(name, fields, used=True):
            ledger.asked.append((number, used))
            return await ledger(name, fields)
        t.ask_ledger = ask_ledger
        return t

    def test_releases_through_the_newest_turn_and_marks_no_tool_use(self):
        import argparse
        args = argparse.Namespace(ledger_ask=True)
        ledger = FakeLedger(f"- own-1: nexus_ssh job {J1} on space: x (declared y).\n")
        ledger.asked = []
        checked = []

        async def ended(host, job, **broker):
            checked.append((host, job, broker))
            return True

        async def main():
            with mock.patch.object(broker_tools, "job_ended", ended), mock.patch.object(broker_tools, "SWEEP_GAP", 0):
                self.turn(args, 7, ledger).kick_job_sweep({"ai": "emma", "home": "/w", "registry": None})
                first = args.job_sweeper
                await first.task
                self.turn(args, 8, ledger).kick_job_sweep()     # the done of turn 8: the same loop, turn 8's asks
                self.assertIs(args.job_sweeper, first)
                await first.task
        asyncio.run(main())
        self.assertEqual(ledger.released, ["own-1", "own-1"])
        self.assertEqual(checked[0], ("space", J1, {"ai": "emma", "home": "/w", "registry": None}))
        self.assertTrue(all(used is False for _, used in ledger.asked))
        self.assertEqual({n for n, _ in ledger.asked}, {7, 8})

    def test_nothing_without_a_binding_or_ledger_asks(self):
        import argparse
        for args, broker in ((argparse.Namespace(ledger_ask=False), {"ai": "a", "home": "/w", "registry": None}),
                             (argparse.Namespace(ledger_ask=True), None)):
            ledger = FakeLedger()
            ledger.asked = []

            async def main():
                self.turn(args, 3, ledger).kick_job_sweep(broker)
            asyncio.run(main())
            self.assertIsNone(getattr(args, "job_sweeper", None))
            self.assertEqual(ledger.asked, [])


class WrapperGone(unittest.TestCase):
    """A job whose wrapper died before it wrote its exit file (killed, or ended with its session: Johnny's own-30 and
    own-13, 2026-12-09) has ended: a wait finds no process naming the job's directory, writes its exit as killed, and
    says so, once; it is released by the sweep. A process table that still names the directory keeps it running, the
    recorded pid reused by another process does not, and a ps that does not run guesses nothing. The real script under
    /bin/sh, with a fake ps on its PATH: the process table is the test's; no time passes (a wait of no seconds)."""

    def wait(self, table, ps_fails=False, with_command=True):
        import os, shutil, subprocess, tempfile
        from pathlib import Path
        home = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, home)
        d = home / ".nexus-jobs" / J1
        d.mkdir(parents=True)
        (d / "out").write_text("partial\n")
        (d / "pid").write_text("4242\n")
        if with_command:
            (d / "command").write_text("python3 long.py\n")
        bin_dir = home / "bin"
        bin_dir.mkdir()
        rows = "\n".join(row.replace("{d}", str(d)) for row in table)
        (bin_dir / "ps").write_text("#!/bin/sh\n" + ("exit 1\n" if ps_fails else f"cat <<'EOF'\n{rows}\nEOF\n"))
        (bin_dir / "ps").chmod(0o755)
        env = {"HOME": str(home), "SHELL": "/bin/sh", "PATH": f"{bin_dir}:/usr/bin:/bin", "LANG": "C"}
        line = broker_tools.job_command("wait", J1, 0)
        said = subprocess.run(["/bin/sh", "-c", line], env=env, cwd=home, capture_output=True, timeout=30).stdout
        exit_file = (d / "exit").read_text().strip() if (d / "exit").exists() else None
        return said, exit_file

    def test_no_process_names_the_job_so_it_ended_killed(self):
        said, exit_file = self.wait(["/sbin/launchd", "sshd: emma@notty", "sh -c something-else"])
        self.assertTrue(said.startswith(f"nexus-job-exit {J1} killed ".encode()), said)
        self.assertEqual(exit_file, "killed")
        result, word = broker_tools.job_reply("space", J1, 0, 0, said)
        self.assertIn("no exit code", result["content"][0]["text"])
        self.assertTrue(result["isError"])
        self.assertEqual(word, "exit killed")

    def test_the_recorded_pid_reused_by_another_process_is_no_sign_of_life(self):
        said, exit_file = self.wait(["4242 /usr/bin/some-other-program", "/sbin/launchd"])
        self.assertTrue(said.startswith(f"nexus-job-exit {J1} killed ".encode()), said)

    def test_a_process_naming_the_job_keeps_it_running(self):
        said, exit_file = self.wait(["/bin/sh -c x nexus-job /bin/bash python3 long.py {d}", "/sbin/launchd"])
        self.assertTrue(said.startswith(f"nexus-job-running {J1} ".encode()), said)
        self.assertIsNone(exit_file)

    def test_a_ps_that_does_not_run_guesses_nothing(self):
        said, exit_file = self.wait([], ps_fails=True)
        self.assertTrue(said.startswith(f"nexus-job-running {J1} ".encode()), said)
        self.assertIsNone(exit_file)

    def test_the_sweep_reads_a_killed_job_as_ended(self):
        async def ssh(arguments, home, cwd, registry, tmp=()):
            return ["ssh-fake"], None

        async def runner(argv, cwd, timeout=None):
            return 0, f"nexus-job-exit {J1} killed 8\npartial\n".encode(), False

        # A home of its own: the call's folder is never made inside a place the AI writes (broker_tools.workdir).
        with mock.patch("sys.stderr"), tempfile.TemporaryDirectory() as home:
            state = asyncio.run(broker_tools.job_ended("space", J1, ai="johnny", home=home, ssh=ssh, runner=runner))
        self.assertIs(state, True)


if __name__ == "__main__":
    unittest.main()
