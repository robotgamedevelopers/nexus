"""Drives the real enrollment helper's journal (nexus_rpc.enroll: prepare, recover, sweep_stages, staging_directory,
Login.poll and commit; Codex's staged_login and promote; account_runtime's store_receipt and
remove_receipt_if_current) with a seeded random walk over a real directory, and writes its trace as a TLA+ module
(EnrollJournalTraceData.tla) for models/EnrollJournalTrace.tla, under which TLC checks that the trace is a behaviour
of models/EnrollJournal.tla.

    python3 enroll_walk.py <seed> <steps> <out.tla> [--faulty-no-sweep | --faulty-keep-pending]

The walk plays what is not the helper's code: the runner starting a helper (begin) and killing it (crash: nothing
of the helper runs after, its staging directory held open for good, so that not even a garbage collection unwinds
it), the vendor's CLI (its login written into the stage, then its exit with status 0 handed to the real Login.poll;
or its end with nothing: cancel, which unwinds the helper as SIGTERM does), a chat renewing the account's own login
(renew), the person signing out (signout) and a chat refusing the login (revoke). A crash is also planted inside a
helper's own steps: before the n-th of its disk operations (each _publish, _forget, promote, store_receipt, rmtree and
stage made), as a SIGKILL would land. Each disk operation the code makes is one record, read back from the disk as
it lies after it: the account's login (Codex's grant_stamp), the receipt, the journal record and each stage.

The account's home and HOME are a directory beside <out.tla>, made afresh: nothing outside it is read or written, no
socket, no clock waited on, no process started (the vendor is the walk's).

--faulty-no-sweep walks the helper before 2026-12-01, which swept nothing (sweep_stages a no-op): a stage a killed
helper left stays, and TLC must find no step for the next login (deadlock). --faulty-keep-pending walks a helper whose
abandon leaves the journal record (_forget a no-op): TLC must find no step for it either.
"""

import json
import os
import random
import shutil as real_shutil
import stat
import sys
import tempfile
from contextlib import contextmanager
from pathlib import Path

FAULTS = ("no-sweep", "keep-pending")
BINARY = "/nonexistent/codex"


class Crash(BaseException):
    """A SIGKILL: nothing of the helper runs after it."""


class FakeProcess:
    """The vendor's CLI after it ended with status 0."""

    def poll(self):
        return 0


class Walk:
    def __init__(self, seed, out, fault):
        self.rng = random.Random(seed)
        self.root = out.parent / f"enroll_walk_{seed}{'_' + fault if fault else ''}"
        if self.root.exists():
            real_shutil.rmtree(self.root)
        self.root.mkdir(mode=0o700, parents=True)
        self.root.chmod(0o700)
        os.environ["HOME"] = str(self.root)
        from nexus_rpc import account_runtime, codex_account, enroll

        self.enroll, self.codex, self.runtime = enroll, codex_account, account_runtime
        self.home = self.root / "fixture"
        self.home.mkdir(mode=0o700)
        self.stamps = {}        # grant_stamp -> the grant's number
        self.grants = 0
        self.stages = {}        # a stage's name -> its number, in the order made
        self.records = []
        self.countdown = 0      # a crash before the n-th disk operation from now; 0: none planted
        self.graveyard = []     # the killed helpers' staging contexts, never unwound
        self.pc = "off"
        self.ctx = self.stage = self.login = None
        self.prior = None
        self.closing = False
        self.install(fault)

    def close(self):
        """The walk is over: the killed helpers' stages unwound now, while the interpreter can, and the directory
        removed. Nothing here is recorded."""
        self.closing = True
        for ctx in self.graveyard + ([self.ctx] if self.ctx is not None else []):
            ctx.__exit__(None, None, None)
        self.graveyard.clear()
        real_shutil.rmtree(self.root)

    # -- the seams: each disk operation of the code, recorded as it is made; a crash planted before one ----------
    def tick(self):
        if self.closing:
            return
        if self.countdown:
            self.countdown -= 1
            if not self.countdown:
                raise Crash()

    def disk(self, name, fn):
        def run(*args, **kwargs):
            self.tick()
            try:
                result = fn(*args, **kwargs)
            except ValueError:
                if name == "publish":
                    self.record("refused")
                raise
            self.record(name)
            return result

        return run

    def install(self, fault):
        enroll = self.enroll
        walk = self

        class Shutil:
            def __getattr__(self, name):
                return getattr(real_shutil, name)

            @staticmethod
            def rmtree(path, *args, **kwargs):
                walk.tick()
                real_shutil.rmtree(path, *args, **kwargs)
                walk.record("rmstage")

        enroll.shutil = Shutil()
        enroll._publish = self.disk("publish", enroll._publish)
        if fault == "keep-pending":
            enroll._forget = self.disk("forget", lambda home, encoded: None)
        else:
            enroll._forget = self.disk("forget", enroll._forget)
        enroll.store_receipt = self.disk("receipt", enroll.store_receipt)
        recover = enroll.recover

        def recovered(*args, **kwargs):
            result = recover(*args, **kwargs)
            self.record("recovered")
            return result

        enroll.recover = recovered
        if fault == "no-sweep":
            enroll.sweep_stages = lambda home: None
        staged = self.codex.staged_login

        @contextmanager
        def staged_login(home, *, resume=None):
            with staged(home, resume=resume) as (staging, promote):
                yield staging, self.disk("promote", promote)

        self.codex.staged_login = staged_login

    # -- the disk as it lies ---------------------------------------------------------------------------------------
    def number(self, stamp):
        if stamp is None:
            return 0
        if stamp not in self.stamps:
            raise SystemExit(f"enroll_walk: a login the walk never wrote: {stamp!r}")
        return self.stamps[stamp]

    def write_grant(self, directory):
        self.grants += 1
        dest = directory / ".codex/auth.json"
        dest.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        record = {"auth_mode": "chatgpt",
                  "tokens": dict.fromkeys(("id_token", "access_token", "refresh_token"), f"walk-{self.grants}")}
        fd, name = tempfile.mkstemp(dir=dest.parent)
        with os.fdopen(fd, "w") as f:
            json.dump(record, f)
        os.replace(name, dest)
        self.stamps[self.codex.grant_stamp(directory)] = self.grants

    def state(self):
        for path in sorted(self.home.iterdir()):
            if path.name.startswith(".signin-") and path.name not in self.stages:
                self.stages[path.name] = len(self.stages) + 1
        with self.runtime.locked_directory(self.home) as fd:
            encoded = self.runtime.read_pending(fd)
        pending = {"prior": 0, "stamp": 0, "stage": 0}
        if encoded is not None:
            p = self.enroll.Pending.decode(encoded)
            pending = {"prior": self.number(p.prior), "stamp": self.number(p.stamp), "stage": self.stages[p.stage]}
        stages = {}
        for name, n in self.stages.items():
            path = self.home / name
            stages[n] = self.number(self.codex.grant_stamp(path)) if path.exists() else -1
        return {"home": self.number(self.codex.grant_stamp(self.home)),
                "receipt": self.runtime.enrolled(self.home, "codex") is not None,
                "pending": pending, "stage": stages}

    def record(self, op):
        if self.closing:
            return
        self.records.append(dict(op=op, **self.state()))

    # -- the steps -------------------------------------------------------------------------------------------------
    def plant(self):
        self.countdown = self.rng.randint(1, 5) if self.rng.random() < 0.3 else 0

    def crashed(self):
        self.record("crash")
        if self.ctx is not None:
            self.graveyard.append(self.ctx)
        self.countdown = 0
        self.pc, self.ctx, self.stage, self.login = "off", None, None, None

    def begin(self):
        self.record("begin")
        self.plant()
        try:
            done, self.prior = self.enroll.prepare(self.home, "codex", self.codex, BINARY, sleep=lambda s: None)
            if done:
                self.pc = "off"
                self.countdown = 0
                return
            self.tick()
            ctx = self.codex.staged_login(self.home)
            self.stage, promote = ctx.__enter__()
            self.ctx = ctx
            self.record("stage")
            self.login = self.enroll.Login("codex", "fixture", self.home, [BINARY], {}, login_home=self.stage,
                                           promote=promote, module=self.codex, binary=BINARY, prior=self.prior)
            self.pc = "vendor"
        except Crash:
            self.crashed()

    def end(self):
        try:
            self.ctx.__exit__(None, None, None)
            self.record("end")
            self.pc, self.ctx, self.stage, self.login = "off", None, None, None
            self.countdown = 0
        except Crash:
            self.crashed()

    def grant(self):
        self.write_grant(self.stage)
        self.record("grant")
        self.pc = "granted"

    def commit(self):
        self.plant()
        self.login.process = FakeProcess()
        try:
            self.login.poll()
        except Crash:
            self.crashed()
            return
        self.end()

    def cancel(self):
        self.record("cancel")
        self.end()

    def renew(self):
        self.write_grant(self.home)
        self.record("renew")

    def signout(self):
        (self.home / ".codex/auth.json").unlink()
        (self.home / self.runtime.RECEIPT).unlink()
        self.record("signout")

    def revoke(self):
        self.runtime.remove_receipt_if_current(self.home, "codex", self.runtime.enrolled(self.home, "codex"))
        self.record("revoke")

    def step(self):
        enrolled = self.runtime.enrolled(self.home, "codex") is not None
        has_login = self.codex.grant_stamp(self.home) is not None
        options = []
        if self.pc == "off":
            options += [self.begin] * 6
            if enrolled:
                options += [self.signout, self.revoke, self.revoke]
        elif self.pc == "vendor":
            options += [self.grant] * 4 + [self.cancel, self.crashed]
        elif self.pc == "granted":
            options += [self.commit] * 4 + [self.cancel, self.crashed]
        if has_login:
            options.append(self.renew)
        self.rng.choice(options)()


def tla(value):
    if isinstance(value, bool):
        return "TRUE" if value else "FALSE"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, str):
        return json.dumps(value)
    if isinstance(value, dict):
        return "[" + ", ".join(f"{k} |-> {tla(v)}" for k, v in value.items()) + "]"
    raise TypeError(value)


def main(argv):
    fault = None
    args = []
    for arg in argv[1:]:
        if arg.startswith("--faulty-"):
            fault = arg[len("--faulty-"):]
            if fault not in FAULTS:
                raise SystemExit(f"enroll_walk: unknown fault {fault}")
        else:
            args.append(arg)
    if len(args) != 3:
        raise SystemExit(__doc__)
    seed, steps, out = int(args[0]), int(args[1]), Path(args[2]).resolve()
    walk = Walk(seed, out, fault)
    for _ in range(steps):
        walk.step()
    walk.close()
    stages = max(len(walk.stages), 1)
    lines = ["---- MODULE EnrollJournalTraceData ----", "EXTENDS Integers",
             f"TraceMaxGrant == {max(walk.grants, 1)}", f"TraceMaxStage == {stages}", "Trace == <<"]
    rows = []
    for r in walk.records:
        tuple_ = "<<" + ", ".join(str(r["stage"].get(n, -1)) for n in range(1, stages + 1)) + ">>"
        rows.append(f"  [op |-> {tla(r['op'])}, home |-> {r['home']}, receipt |-> {tla(r['receipt'])}, "
                    f"pending |-> {tla(r['pending'])}, stage |-> {tuple_}]")
    lines.append(",\n".join(rows))
    lines += [">>", "===="]
    out.write_text("\n".join(lines) + "\n")
    ops = {}
    for r in walk.records:
        ops[r["op"]] = ops.get(r["op"], 0) + 1
    print(f"enroll_walk: seed {seed}, {len(walk.records)} records, {walk.grants} grants, {stages} stages: "
          + ", ".join(f"{k} {v}" for k, v in sorted(ops.items())))
    if not walk.records:
        raise SystemExit("enroll_walk: no records")


if __name__ == "__main__":
    main(sys.argv)
