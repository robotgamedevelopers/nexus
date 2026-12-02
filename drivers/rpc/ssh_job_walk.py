"""Drives the real nexus_ssh job script and the driver's reading of it (nexus_rpc.broker_tools: JOB_SCRIPT,
job_command, job_reply) with a seeded random walk, and writes its trace as a TLA+ module (SshJobTraceData.tla) for
models/SshJobTrace.tla, under which TLC checks that the trace is a behaviour of models/SshJob.tla.

    python3 ssh_job_walk.py <seed> <steps> <out.tla> [--faulty-attached | --faulty-prune-exited]

The walk stands in for ssh and the machine: it runs each remote command line job_command builds with /bin/sh -c, in
a home directory of its own under a temporary directory, as sshd runs it with the login shell; nothing leaves this
machine. Each job's command is a loop that ends with the exit code the walk writes for it (Finish). A run waits 0
seconds and a wait looks once (timeoutSeconds 0); a call given up is a wait of 30 seconds whose process group the walk
kills while it waits, as a harness's deadline or a dropped connection ends the ssh; a day passing sets the job's files
three days back. Each record is one step of SshJob.tla and the state after it: each job's directory (none, running,
exited, collected, gone) and exit code read off the machine's files, what ended it (the walk knows), and what the AI
was told, read off job_reply's answers.

It is a function of its arguments but for the time the processes take: its random numbers come from the seed, and it
waits on files and processes only, each with a bound.

--faulty-attached walks nexus_ssh before SshJob.tla, whose call was the command itself (AttachedSpec): a call given
up ends the job, and TLC must reject the trace with TraceMatches violated. --faulty-prune-exited walks a script that
removes old jobs by the age of their exit file, collected or not (PruneExitedSpec): TLC must reject it too.
"""

import json
import os
import random
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from nexus_rpc import broker_tools

JOBS = ("a", "b", "c", "d", "e", "f", "g", "h")
CODES = (1, 2)
FAULTS = ("attached", "prune-exited")
HOST = "bench"


def job_id(j):
    return f"{JOBS.index(j) + 10:016x}"


class Walk:
    def __init__(self, seed, steps, faulty, home):
        self.rng = random.Random(seed)
        self.steps = steps
        self.faulty = faulty
        self.home = Path(home)
        self.env = {"HOME": str(self.home), "SHELL": "/bin/sh", "PATH": "/usr/bin:/bin:/usr/sbin:/sbin",
                    "LANG": "C"}
        self.script = broker_tools.JOB_SCRIPT
        if faulty == "prune-exited":
            assert "-name collected" in self.script and "${f%/collected}" in self.script
            self.script = self.script.replace("-name collected", "-name exit").replace("${f%/collected}", "${f%/exit}")
        self.started = set()
        self.attached = {}          # --faulty-attached: each job's process, the call itself
        self.code = {j: 0 for j in JOBS}
        self.ended_by = {j: "" for j in JOBS}
        self.aged = {j: False for j in JOBS}
        self.told = {j: "nothing" for j in JOBS}
        self.told_code = {j: 0 for j in JOBS}
        self.reported = {j: False for j in JOBS}
        self.taken = 0
        self.records = []

    def command(self, j):
        release = self.home / f"release-{j}"
        return f'while [ ! -e "{release}" ]; do sleep 0.02; done; exit "$(cat "{release}")"'

    def line(self, verb, j, seconds):
        saved, broker_tools.JOB_SCRIPT = broker_tools.JOB_SCRIPT, self.script
        try:
            return broker_tools.job_command(verb, job_id(j), seconds, self.command(j) if verb == "run" else None)
        finally:
            broker_tools.JOB_SCRIPT = saved

    def remote(self, verb, j, seconds=0):
        """One call: the remote command line run as sshd runs it, read back as the driver reads it."""
        done = subprocess.run(["/bin/sh", "-c", self.line(verb, j, seconds)], env=self.env, cwd=self.home,
                              stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              timeout=30, start_new_session=True)
        result, said = broker_tools.job_reply(HOST, job_id(j), seconds, done.returncode, done.stdout)
        self.tell(j, said, result)

    def tell(self, j, said, result):
        if said == "running":
            self.told[j] = "running"
        elif said.startswith("exit "):
            self.told[j], self.told_code[j], self.reported[j] = "exit", int(said.split()[1]), True
        elif said == "refused" and "has no job" in result["content"][0]["text"]:
            self.told[j] = "unknown"
        else:
            raise SystemExit(f"ssh_job_walk.py: job {j}: {said}: {result['content'][0]['text'][:300]}")

    def folder(self, j):
        return self.home / ".nexus-jobs" / job_id(j)

    def state(self, j):
        if self.faulty == "attached":
            proc = self.attached.get(j)
            if proc is None:
                return "none"
            return "running" if proc.poll() is None else ("collected" if self.reported[j] else "exited")
        d = self.folder(j)
        if not d.is_dir():
            return "gone" if j in self.started else "none"
        if (d / "collected").exists():
            return "collected"
        return "exited" if (d / "exit").exists() else "running"

    def read_code(self, j):
        if self.faulty == "attached":
            proc = self.attached.get(j)
            if proc is not None and proc.poll() is not None:
                self.code[j] = proc.returncode if proc.returncode >= 0 else 128 - proc.returncode
            return
        exit_file = self.folder(j) / "exit"
        if exit_file.exists():
            self.code[j] = int(exit_file.read_text().strip())

    def settle(self, j, until, what):
        deadline = time.monotonic() + 10
        while not until():
            if time.monotonic() > deadline:
                raise SystemExit(f"ssh_job_walk.py: job {j} did not {what} within 10 s")
            time.sleep(0.01)

    def record(self, op, j, c=0):
        for k in JOBS:
            self.read_code(k)
        self.records.append({
            "op": op, "j": j, "c": c, "job": {k: self.state(k) for k in JOBS}, "code": dict(self.code),
            "endedBy": dict(self.ended_by), "aged": dict(self.aged), "told": dict(self.told),
            "toldCode": dict(self.told_code), "reported": dict(self.reported), "steps": self.taken})

    def start(self, j):
        self.started.add(j)
        if self.faulty == "attached":
            # The code before SshJob.tla: the call is the command, attached to it.
            self.attached[j] = subprocess.Popen(["/bin/sh", "-c", self.command(j)], env=self.env, cwd=self.home,
                                                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                                stderr=subprocess.DEVNULL, start_new_session=True)
            self.told[j] = "running"
        else:
            self.remote("run", j)

    def finish(self, j, c):
        (self.home / f"release-{j}").write_text(f"{c}\n")
        self.ended_by[j] = "command"
        self.settle(j, lambda: self.state(j) != "running", "end")

    def wait(self, j):
        if self.faulty == "attached":
            if self.state(j) == "running":
                self.told[j] = "running"
            elif self.state(j) == "exited":
                self.read_code(j)
                self.told[j], self.told_code[j], self.reported[j] = "exit", self.code[j], True
            return
        self.remote("wait", j)
        if self.told[j] == "exit":
            self.aged[j] = False

    def give_up(self, j):
        if self.faulty == "attached":
            proc = self.attached[j]
            os.killpg(proc.pid, signal.SIGKILL)
            proc.wait()
            self.ended_by[j] = "call"
            return
        call = subprocess.Popen(["/bin/sh", "-c", self.line("wait", j, 30)], env=self.env, cwd=self.home,
                                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                start_new_session=True)
        time.sleep(0.2)
        os.killpg(call.pid, signal.SIGKILL)
        call.wait()
        # Had the call ended the job, its exit would be written now.
        time.sleep(0.1)

    def age(self, j):
        then = time.time() - 3 * 86400
        for name in os.listdir(self.folder(j)):
            os.utime(self.folder(j) / name, (then, then))
        self.aged[j] = True

    def choices(self):
        """Each step the walk can take now, as often as it should weigh: new jobs come slowly, so that old ones have
        ended, been collected and aged when a run removes what is a day old."""
        options = []
        for j in JOBS:
            s = self.state(j)
            if s == "none" and not any(self.state(k) == "none" for k in JOBS[:JOBS.index(j)]):
                options += [("start", j, 0)]
            if s == "running":
                options += [("finish", j, c) for c in CODES]
                if self.told[j] != "nothing":
                    options += [("giveup", j, 0)] * 3
            if self.told[j] != "nothing":
                options += [("wait", j, 0)]
            if s in ("exited", "collected") and not self.aged[j] and self.faulty != "attached":
                options += [("age", j, 0)] * 2
        return options

    def main(self):
        while len(self.records) < self.steps:
            options = self.choices()
            if not options:
                break
            op, j, c = self.rng.choice(options)
            if op != "wait":
                self.taken += 1
            getattr(self, {"giveup": "give_up"}.get(op, op))(j) if op != "finish" else self.finish(j, c)
            self.record(op, j, c)

    def end(self):
        for j in JOBS:
            (self.home / f"release-{j}").write_text("1\n")
        for proc in self.attached.values():
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            proc.wait()
        for j in JOBS:
            if self.faulty != "attached" and self.folder(j).is_dir():
                self.settle(j, lambda j=j: self.state(j) != "running", "end at the walk's end")


def tla(value):
    if isinstance(value, bool):
        return "TRUE" if value else "FALSE"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, str):
        return json.dumps(value)
    if isinstance(value, dict):
        return "(" + " @@ ".join(f"{tla(k)} :> {tla(v)}" for k, v in sorted(value.items())) + ")"
    raise TypeError(value)


def write(walk, out):
    rows = []
    for r in walk.records:
        rows.append("[" + ", ".join(f"{key} |-> {tla(r[key])}" for key in (
            "op", "j", "c", "job", "code", "endedBy", "aged", "told", "toldCode", "reported", "steps")) + "]")
    Path(out).write_text(
        "------------------------ MODULE SshJobTraceData ------------------------\n"
        "\\* Written by drivers/rpc/ssh_job_walk.py: a trace of the real nexus_ssh job script and the driver's reading\n"
        "\\* of it, for SshJobTrace.tla.\n"
        "EXTENDS TLC\n"
        f"TraceJobs == {{{', '.join(tla(j) for j in JOBS)}}}\nTraceCodes == {{{', '.join(map(str, CODES))}}}\n"
        f"TraceMaxSteps == {max(1, walk.taken)}\n"
        "Trace == <<\n    " + ",\n    ".join(rows) + "\n>>\n"
        "=============================================================================\n")


def main():
    seed, steps, out = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    faulty = None
    for arg in sys.argv[4:]:
        if arg.startswith("--faulty-") and arg.removeprefix("--faulty-") in FAULTS:
            faulty = arg.removeprefix("--faulty-")
        else:
            raise SystemExit(f"ssh_job_walk.py: unknown argument {arg}")
    home = tempfile.mkdtemp(prefix="nexus-ssh-job-walk-")
    try:
        walk = Walk(seed, steps, faulty, Path(home).resolve())
        try:
            walk.main()
        finally:
            walk.end()
        write(walk, out)
    finally:
        shutil.rmtree(home, ignore_errors=True)
    kinds = {}
    for r in walk.records:
        kinds[r["op"]] = kinds.get(r["op"], 0) + 1
    print(json.dumps({"records": len(walk.records), "steps": kinds}, sort_keys=True))


if __name__ == "__main__":
    main()
