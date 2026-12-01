"""The renewal's trace walk (models/RenewalTrace.tla): a seeded random walk of src/server/nexus-claude-auth's renewer
and access, over a fake token endpoint that rotates refresh tokens and ends the whole login on a reuse, with a fake
clock, and with runs cut (os._exit in a forked child) at every point. Each step() the helper takes, each request the
fake endpoint takes, and each event around them (time passing, a driver's access, a turn starting or ending, a run
cut) is a record: the step and the state after it, read from the files as they lie. It writes them as a TLA+ module.

  python3 renewal_walk.py SEED STEPS OUT.tla [--faulty-resend]

--faulty-resend runs the helper reading its resend's journal as a first request's (a third send of a refresh token
whose outcome is unknown): the trace then has a step the model cannot take.

An older helper (tests/server/legacy_claude_auth.py, the helper before the server owned renewal, as a driver adopted
across a swap runs it) is run too, on a driver's access to a grant near its end, its Claude CLI replaced by the fake
endpoint: it must refuse at the journal's guard.

The walk starts as Renewal.tla's Init allows, by the seed: SEED % 4 == 1, the journal the stored grant's guard; else at
an upgrade, an older helper's stage of the stored grant left by a cut: 3, untouched (its CLI never reached the
endpoint); 0, spent with its answer lost; 2, spent with its answer written back into the stage. Grants are numbered by
their refresh token (a reply with no access token keeps the old one).

No network, no real time, no outside service: the clock is the walk's, the endpoint is in this process (a forked child
of it), and every file is under a temporary directory.
"""
import hashlib
import json
import os
import random
import runpy
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
HELPER = HERE.parent.parent / "src" / "server" / "nexus-claude-auth"
LEGACY = HERE / "legacy_claude_auth.py"
EMAIL = "renewal@example.test"
TOKEN_URL = "https://platform.claude.com/v1/oauth/token"
CLIENT = "00000000-1111-4222-8333-444444444444"
LIFE = 8 * 60 * 60 * 1000
MARGIN = 60 * 1000
T0 = 1_800_000_000_000
PROCS = ("a", "b")
MAX_GRANT = 30


def access_token(n):
    return "zqacc%03dvw" % n


def refresh_token(n):
    return "zqref%03dvw" % n


def number(tok):
    return int(tok[5:8])


class World:
    def __init__(self, root, seed, faulty):
        self.root = root
        start = {1: "guard", 2: "written", 3: "untouched", 0: "spent"}[seed % 4]
        self.looked = start == "guard"
        self.rng = random.Random(seed)
        self.faulty = faulty
        self.account = root / "accounts" / "work"
        self.account.mkdir(parents=True, mode=0o700)
        (root / "accounts").chmod(0o700)
        self.claude = root / "claude"
        # The installed CLI as the helper reads it: its production OAuth settings, among other configurations.
        self.claude.write_bytes(b"\0junk{BASE_API_URL:\"http://localhost:3000\",TOKEN_URL:\"http://localhost:3000/v1/oauth/token\"}"
                                b"var a={BASE_API_URL:\"https://api.anthropic.com\",X:1,TOKEN_URL:\"" + TOKEN_URL.encode() +
                                b"\",Y:2,CLIENT_ID:\"" + CLIENT.encode() + b"\"};\0")
        self.provider = root / "provider.json"
        self.records = root / "records.jsonl"
        self.clock = T0
        self.turn = 0
        self.out = "none"
        self.forced = False
        self.h = runpy.run_path(str(HELPER))
        self.g = self.h["main"].__globals__
        self.g["clock"] = lambda: self.clock
        if start in ("spent", "written"):
            self.save_provider({"live": [2], "minted": 2, "presented": {"1": 1}})
        else:
            self.save_provider({"live": [1], "minted": 1, "presented": {}})
        store = {"version": 1, "email": EMAIL, "obtainedAt": T0,
                 "credential": {"accessToken": access_token(1), "refreshToken": refresh_token(1),
                                "expiresAt": T0 + LIFE, "scopes": ["user:profile", "user:inference"]}}
        raw = json.dumps(store).encode()
        fd = os.open(self.account / "verified-claude.json", os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        os.write(fd, raw)
        os.close(fd)
        if start == "guard":
            # The journal at rest, as the renewer's first look at an account in use leaves it (models/Renewal.tla Init).
            with self.g["locked_account"](self.account) as dfd:
                self.g["guard"](dfd, store)
        else:
            # An older helper's stage, as its refresh_and_save leaves it when cut: the stored grant staged for its CLI
            # (or the grant the CLI wrote back), bound to the store by its digest, with no phase.
            stage = self.account / ".verified-claude-renew"
            (stage / "config").mkdir(parents=True, mode=0o700)
            (stage / "tmp").mkdir(mode=0o700)
            stage.chmod(0o700)
            staged = dict(store["credential"])
            if start == "written":
                staged.update(accessToken=access_token(2), refreshToken=refresh_token(2), expiresAt=T0 + LIFE)
            key = hashlib.sha256(json.dumps(store, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
            for name, value in (("config/.credentials.json", {"claudeAiOauth": staged}),
                                ("config/.claude.json", {"oauthAccount": {"emailAddress": EMAIL}}),
                                ("source.json", {"sha256": key})):
                fd = os.open(stage / name, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
                os.write(fd, json.dumps(value).encode())
                os.close(fd)
        # The start, as the first record: which of Renewal.tla's initial states the code is in.
        self.record("start", "none", False)

    # ---- the fake endpoint, its state in a file (a forked child changes it) ----

    def load_provider(self):
        return json.loads(self.provider.read_text())

    def save_provider(self, state):
        temp = self.provider.with_suffix(".tmp")
        temp.write_text(json.dumps(state))
        os.replace(temp, self.provider)

    def take(self, body):
        """The endpoint takes a refresh: a live token is spent and the next grant minted; a spent one is reuse."""
        request = json.loads(body)
        assert request["grant_type"] == "refresh_token" and request["client_id"] == CLIENT, request
        assert request["scope"] == "user:profile user:inference"
        n = number(request["refresh_token"])
        state = self.load_provider()
        state["presented"][str(n)] = state["presented"].get(str(n), 0) + 1
        if n in state["live"]:
            new = state["minted"] + 1
            state["live"] = [g for g in state["live"] if g != n] + [new]
            state["minted"] = new
            self.save_provider(state)
            return 200, json.dumps({"access_token": access_token(new), "refresh_token": refresh_token(new),
                                    "expires_in": LIFE // 1000, "scope": "user:profile user:inference"}).encode()
        state["live"] = []
        self.save_provider(state)
        return 400, b'{"error":"invalid_grant","error_description":"Refresh token not found or invalid"}'

    # ---- what the files say ----

    def stored(self):
        return json.loads((self.account / "verified-claude.json").read_text())

    def age(self):
        store = self.stored()
        end = store["credential"]["expiresAt"]
        obtained = store.get("obtainedAt", end - LIFE)
        if self.clock >= end - MARGIN:
            return "ended"
        return "due" if self.clock >= obtained + (end - obtained) // 2 else "fresh"

    def journal(self):
        j = self.account / ".verified-claude-renew"
        if not j.exists():
            return "none"
        source = j / "source.json"
        if not source.exists():
            return "partial"
        record = json.loads(source.read_text())
        key = hashlib.sha256(json.dumps(self.stored(), sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        got = 0
        if "phase" not in record:
            # An older helper's stage: the grant its CLI wrote back, if other than the stored one.
            try:
                staged = json.loads((j / "config" / ".credentials.json").read_text()).get("claudeAiOauth") or {}
            except (OSError, ValueError):
                staged = {}
            refresh = staged.get("refreshToken") if isinstance(staged, dict) else None
            if refresh and refresh != self.stored()["credential"]["refreshToken"]:
                got = number(refresh)
        return {"mine": record["sha256"] == key, "phase": record.get("phase", "legacy"), "got": got}

    def phase(self):
        j = self.journal()
        return j["phase"] if isinstance(j, dict) else j

    def stale(self):
        j = self.journal()
        return j == "partial" or (isinstance(j, dict) and not j["mine"])

    def written(self):
        """The grant in the store's temporary file (0: none)."""
        path = self.account / ".verified-claude.write"
        if not path.exists():
            return 0
        return number(json.loads(path.read_text())["credential"]["refreshToken"])

    def record(self, op, proc, locked):
        provider = self.load_provider()
        row = {"op": op, "proc": proc, "store": number(self.stored()["credential"]["refreshToken"]), "age": self.age(),
               "tmp": self.written(), "journal": self.journal(),
               "live": sorted(provider["live"]), "presented": provider["presented"], "turn": self.turn,
               "out": self.out, "locked": locked, "forced": self.forced}
        with self.records.open("a") as f:
            f.write(json.dumps(row) + "\n")

    # ---- a run of renew, in a forked child, which may be cut ----

    def renew(self, proc):
        cut_at = self.rng.choice([None] * 6 + ["lock", "clear", "journal-dir", "journal", "reply", "store-written",
                                               "save", "revoke", "send"])
        answer = self.rng.choice(["ok"] * 6 + ["lost", "unlanded", "never-left", "refused", "500", "no-life", "no-access",
                                               "no-refresh"])
        self.looked = True
        busy = self.turn != 0
        # --now: as the server asks after a driver's token was refused
        self.forced = self.rng.random() < 0.2
        read, write = os.pipe()
        child = os.fork()
        if child == 0:
            os.close(read)
            self.out = "none"
            g = self.g
            world = self
            last = []

            def step(name):
                # A step that ends the run (it releases the lock in the model) carries its outcome; a run is never
                # cut after it, as nothing of the run is left to cut.
                ends = None
                if name == "lost":
                    ends = "interrupted" if world.phase() == "resending" else "deferred"
                elif name == "revoke":
                    ends = "revoked" if world.phase() == "revoked" else "interrupted"
                elif name == "poison":
                    ends = "deferred"
                elif name == "clear" and last and last[-1] in ("save", "reply"):
                    ends = "renewed" if last[-1] == "save" else "deferred"
                world.out = ends or "none"
                world.record(name, proc, ends is None)
                last.append(name)
                if name == cut_at and ends is None:
                    os._exit(70)

            class Transport:
                def connect(self, url):
                    assert url == TOKEN_URL
                    if answer == "never-left":
                        raise g["NeverLeft"]()
                    return object()

                def exchange(self, conn, url, body):
                    if answer == "unlanded":
                        # a timeout before the endpoint took the request: nothing presented, the outcome unknown
                        world.record("send", proc, True)
                        if cut_at == "send":
                            os._exit(70)
                        raise g["Unknown"]()
                    if answer == "refused":
                        world.record("send", proc, True)
                        if cut_at == "send":
                            os._exit(70)
                        return 429, b'{"error":"rate_limited"}'
                    status, data = world.take(body)
                    world.record("send", proc, True)
                    if cut_at == "send":
                        os._exit(70)
                    if answer == "lost":
                        raise g["Unknown"]()
                    if answer == "500" and status == 200:
                        return 500, b"{}"
                    if answer == "no-life" and status == 200:
                        # a grant with no expires_in: kept, with a short life, for its refresh token
                        reply = json.loads(data)
                        del reply["expires_in"]
                        return status, json.dumps(reply).encode()
                    if answer == "no-access" and status == 200:
                        # a new refresh token and no access token: kept, the old access token with it
                        reply = json.loads(data)
                        reply["access_token"] = ""
                        return status, json.dumps(reply).encode()
                    if answer == "no-refresh" and status == 200:
                        # nothing nexus could send next: as an unknown outcome
                        reply = json.loads(data)
                        del reply["refresh_token"]
                        reply["access_token"] = None
                        return status, json.dumps(reply).encode()
                    return status, data

            g["step"] = step
            g["TRANSPORT"] = Transport()
            if self.faulty:
                # A resend's journal read as a first request's: its refresh token sent a third time.
                real = g["journal_state"]

                def faulty(dfd):
                    state = real(dfd)
                    if isinstance(state, dict) and state.get("phase") == "resending":
                        return dict(state, phase="sending")
                    return state
                g["journal_state"] = faulty
            try:
                with g["locked_account"](self.account) as dfd:
                    outcome = g["renew"](self.claude, self.account, dfd, EMAIL, busy, self.forced)
            except BaseException as e:      # a refusal is a failure of the walk
                os.write(write, ("error " + type(e).__name__).encode())
                os._exit(1)
            released = world.out != "none"
            os.write(write, (outcome + (" released" if released else "")).encode())
            os._exit(0)
        os.close(write)
        said = b""
        while chunk := os.read(read, 256):
            said += chunk
        os.close(read)
        _, status = os.waitpid(child, 0)
        code = os.waitstatus_to_exitcode(status)
        self.forced = False
        if code == 70:
            self.out = "crash"
            self.record("crash", proc, False)
            return
        if code != 0:
            raise SystemExit("the renewal run failed: " + said.decode())
        words = said.decode().split()
        self.out = words[0]
        if len(words) == 1:
            self.record("done", proc, False)

    def sign_in(self):
        """The person signs in again (enroll's save, and its journal cleared): a new login from the endpoint."""
        state = self.load_provider()
        new = state["minted"] + 1
        state["minted"] = new
        state["live"] = sorted(state["live"] + [new])
        self.save_provider(state)
        g = self.g
        grant = {"accessToken": access_token(new), "refreshToken": refresh_token(new), "expiresAt": self.clock + LIFE,
                 "scopes": ["user:profile", "user:inference"]}
        with g["locked_account"](self.account) as dfd:
            g["keep_sign_in"](dfd, self.account, EMAIL, grant, self.clock)
        self.out = "none"
        self.record("sign-in", "none", False)

    def access(self):
        g = self.g
        try:
            with g["locked_account"](self.account) as dfd:
                grant = g["access"](self.account, dfd, EMAIL)
            return grant["accessToken"]
        except g["Refusal"] as r:
            return {14: "wait", 16: "interrupted", 12: "revoked"}[r.code]

    def legacy(self):
        """An older helper's access, for a driver, to the stored grant near its end, no turn running: it renews through
        its Claude CLI (here the fake endpoint) unless the journal's guard turns it away. In a forked child."""
        read, write = os.pipe()
        child = os.fork()
        if child == 0:
            os.close(read)
            world = self
            lg = runpy.run_path(str(LEGACY))["main"].__globals__

            class Clock:
                @staticmethod
                def time():
                    return world.clock / 1000
            lg["time"] = Clock

            def cli_renew(claude, stage):
                grant = lg["validate"](json.loads((stage / "config" / ".credentials.json").read_text())["claudeAiOauth"])
                status, data = world.take(json.dumps({"grant_type": "refresh_token", "client_id": CLIENT,
                                                      "refresh_token": grant["refreshToken"],
                                                      "scope": "user:profile user:inference"}).encode())
                if status != 200:
                    raise lg["Refusal"](12)
                reply = json.loads(data)
                return dict(grant, accessToken=reply["access_token"], refreshToken=reply["refresh_token"],
                            expiresAt=world.clock + reply["expires_in"] * 1000)
            lg["renew"] = cli_renew
            code = 0
            try:
                with lg["locked_account"](self.account) as dfd:
                    store = lg["read_store"](self.account, EMAIL)
                    grant = lg["validate"](store.get("credential"))
                    if grant["expiresAt"] <= self.clock + lg["REFRESH_MARGIN"]:
                        lg["refresh_and_save"](self.claude, self.account, dfd, store)
            except lg["Refusal"] as e:
                code = e.code
            except BaseException as e:
                os.write(write, ("error " + type(e).__name__).encode())
                os._exit(1)
            os.write(write, str(code).encode())
            os._exit(0)
        os.close(write)
        said = b""
        while chunk := os.read(read, 256):
            said += chunk
        os.close(read)
        _, status = os.waitpid(child, 0)
        if os.waitstatus_to_exitcode(status) != 0:
            raise SystemExit("the older helper's run failed: " + said.decode())
        self.out = "refused" if said == b"12" else "none"
        self.record("legacy", "none", False)

    def tick(self):
        store = self.stored()
        end = store["credential"]["expiresAt"]
        obtained = store.get("obtainedAt", end - LIFE)
        half = obtained + (end - obtained) // 2
        self.clock = half if self.clock < half else end - MARGIN
        self.out = "none"
        self.record("tick", "none", False)

    def walk(self, steps):
        for _ in range(steps):
            if self.load_provider()["minted"] >= MAX_GRANT - 1:
                break
            r = self.rng.random()
            if r < 0.04 or (r < 0.2 and self.journal() != "none" and self.access() in ("interrupted", "revoked")):
                self.sign_in()
            elif r < 0.45:
                self.renew(self.rng.choice(PROCS))
            elif r < 0.5 and self.age() == "ended" and self.turn == 0 and self.looked:
                self.legacy()
            elif r < 0.6 and self.age() != "ended" and not self.stale() and self.phase() != "legacy":
                # time passes only while the journal is the stored grant's, and no older helper's stage (Renewal.tla
                # Tick: the renewer's minute repairs either)
                self.tick()
            elif r < 0.75:
                got = self.access()
                self.out = "token" if got not in ("wait", "interrupted", "revoked") else got
                self.record("access", "none", False)
            elif r < 0.9 and self.turn == 0:
                got = self.access()
                if got in ("wait", "interrupted", "revoked"):
                    self.out = got
                    self.record("access", "none", False)
                else:
                    # the turn holds the stored grant's access token (named, as every grant here, by its refresh token)
                    self.turn = number(self.stored()["credential"]["refreshToken"])
                    self.out = "token"
                    self.record("turn-start", "none", False)
            elif self.turn != 0:
                self.turn = 0
                self.out = "none"
                self.record("turn-end", "none", False)


def tla(value):
    if isinstance(value, bool):
        return "TRUE" if value else "FALSE"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, str):
        return '"' + value + '"'
    raise TypeError(value)


def write(rows, out):
    body = []
    for r in rows:
        j = r["journal"]
        if isinstance(j, str):
            j = {"st": j, "mine": False, "phase": "none", "got": 0}
        else:
            j = {"st": "record", **j}
        journal = "[st |-> %s, mine |-> %s, phase |-> %s, got |-> %d]" % (tla(j["st"]), tla(j["mine"]), tla(j["phase"]),
                                                                         j["got"])
        presented = "<<" + ", ".join(str(r["presented"].get(str(g), 0)) for g in range(1, MAX_GRANT + 1)) + ">>"
        tmp = r["tmp"]
        body.append("[op |-> %s, proc |-> %s, store |-> %d, age |-> %s, tmp |-> %s, journal |-> %s, live |-> {%s}, "
                    "presented |-> %s, turn |-> %d, out |-> %s, locked |-> %s, forced |-> %s]" % (
                        tla(r["op"]), tla(r["proc"]), r["store"], tla(r["age"]), tla(tmp), journal,
                        ", ".join(str(g) for g in r["live"]), presented, r["turn"], tla(r["out"]), tla(r["locked"]), tla(r["forced"])))
    Path(out).write_text(
        "------------------------- MODULE RenewalTraceData -------------------------\n"
        "TraceMaxGrant == %d\n" % MAX_GRANT +
        "Trace == <<\n    " + ",\n    ".join(body) + "\n>>\n"
        "=============================================================================\n")


def main():
    seed, steps, out = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    faulty = "--faulty-resend" in sys.argv[4:]
    os.umask(0o077)
    with tempfile.TemporaryDirectory(prefix="renewal-walk-") as raw:
        world = World(Path(raw), seed, faulty)
        world.walk(steps)
        rows = [json.loads(line) for line in world.records.read_text().splitlines()] if world.records.exists() else []
    if not rows:
        raise SystemExit("the walk took no step")
    write(rows, out)
    print("renewal walk: seed %d, %d records, %d grants minted" % (seed, len(rows), max(
        r["store"] for r in rows)))


if __name__ == "__main__":
    main()
