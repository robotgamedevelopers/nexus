"""The renewer of a verified Claude login (src/server/nexus-claude-auth renew and access; models/Renewal.tla), over a
fake token endpoint that rotates refresh tokens and ends the whole login when one is presented again. No network, no
real time: the clock is the test's, the endpoint is a file in a temporary directory, and every crash is a forked
child's os._exit at one of the helper's steps.

  python3 -I claude_auth_renewal_test.py <nexus-claude-auth>
"""
import fcntl
import hashlib
import json
import os
from pathlib import Path
import runpy
import stat
import subprocess
import sys
import tempfile
import unittest

HELPER = Path(sys.argv.pop(1)).resolve()
HERE = Path(__file__).resolve().parent
EMAIL = "work@example.test"
LIFE = 8 * 60 * 60 * 1000
T0 = 1_800_000_000_000
CLIENT = "00000000-1111-4222-8333-444444444444"
TOKEN_URL = "https://platform.claude.com/v1/oauth/token"


# Made of letters nothing else here writes, so that a run of them anywhere is a leak.
def access_of(n):
    return "qzjxaccess%02dkv" % n


def refresh_of(n):
    return "qzjxrefresh%02dkw" % n


def cli_file(path, *, extra=b""):
    """The installed CLI as the helper reads it: a local configuration, then the production one, then `extra`."""
    path.write_bytes(b"\0{BASE_API_URL:\"http://localhost:3000\",TOKEN_URL:\"http://localhost:3000/v1/oauth/token\","
                     b"CLIENT_ID:\"22222222-2222-4222-8222-222222222222\"}var a={BASE_API_URL:\"https://api.anthropic.com\","
                     b"TOKEN_URL:\"" + TOKEN_URL.encode() + b"\",CLIENT_ID:\"" + CLIENT.encode() + b"\"};" + extra)
    path.chmod(0o700)


class Endpoint:
    """The token endpoint: it rotates, and a refresh token presented again ends the whole login (reuse is fatal).
    Its state is a file, so that a forked child's requests count."""

    def __init__(self, path):
        self.path = path
        self.write({"live": [1], "minted": 1, "presented": {}})

    def read(self):
        return json.loads(self.path.read_text())

    def write(self, state):
        temp = self.path.with_suffix(".tmp")
        temp.write_text(json.dumps(state))
        os.replace(temp, self.path)

    def presented(self, n):
        """How often refresh token n reached the endpoint's grant (it may have been spent)."""
        return self.read()["presented"].get(str(n), 0)

    def sent(self, n):
        """How often refresh token n was sent at all: every request, answered, refused or lost on the way."""
        return self.read().get("sent", {}).get(str(n), 0)

    def count_send(self, body):
        n = int(json.loads(body)["refresh_token"][11:13])
        state = self.read()
        sent = state.setdefault("sent", {})
        sent[str(n)] = sent.get(str(n), 0) + 1
        self.write(state)

    def take(self, body):
        request = json.loads(body)
        assert request["client_id"] == CLIENT and request["grant_type"] == "refresh_token", "not the CLI's refresh"
        assert request["scope"] == "user:profile user:inference", "not the grant's scopes"
        n = int(request["refresh_token"][11:13])
        state = self.read()
        state["presented"][str(n)] = state["presented"].get(str(n), 0) + 1
        if n not in state["live"]:
            state["live"] = []
            self.write(state)
            return 400, b'{"error":"invalid_grant"}'
        new = state["minted"] + 1
        state["live"] = [g for g in state["live"] if g != n] + [new]
        state["minted"] = new
        self.write(state)
        return 200, json.dumps({"access_token": access_of(new), "refresh_token": refresh_of(new),
                                "expires_in": LIFE // 1000, "scope": "user:profile user:inference"}).encode()


class Renewal(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.account = self.root / "accounts" / "work"
        self.account.mkdir(parents=True, mode=0o700)
        self.claude = self.root / "claude"
        cli_file(self.claude)
        self.endpoint = Endpoint(self.root / "endpoint.json")
        self.now = T0
        self.g = runpy.run_path(str(HELPER))["main"].__globals__
        self.g["clock"] = lambda: self.now
        self.store(1, obtained=T0)

    def store(self, n, obtained):
        data = {"version": 1, "email": EMAIL, "obtainedAt": obtained,
                "credential": {"accessToken": access_of(n), "refreshToken": refresh_of(n), "expiresAt": obtained + LIFE,
                               "scopes": ["user:profile", "user:inference"]}}
        self.write_private(self.account / "verified-claude.json", data)

    @staticmethod
    def write_private(path, value):
        path.unlink(missing_ok=True)
        handle = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
        os.write(handle, json.dumps(value).encode())
        os.close(handle)

    def stored(self):
        return json.loads((self.account / "verified-claude.json").read_text())["credential"]["accessToken"]

    def journal(self):
        return self.account / ".verified-claude-renew"

    def at_rest(self):
        """The journal is the stored grant's guard (no grant in it), as an older helper must read it."""
        record = json.loads((self.journal() / "source.json").read_text())
        store = json.loads((self.account / "verified-claude.json").read_text())
        key = hashlib.sha256(json.dumps(store, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        return record == {"version": 2, "sha256": key, "phase": "guard"} and \
            json.loads((self.journal() / "config" / ".credentials.json").read_text()) == {}

    def transport(self, answer, cut):
        g, endpoint = self.g, self.endpoint

        class Fake:
            def connect(self, url):
                assert url == TOKEN_URL
                if answer == "never-left":
                    raise g["NeverLeft"]()
                return object()

            def exchange(self, conn, url, body):
                endpoint.count_send(body)
                if answer == "429":
                    return 429, b'{"error":"rate_limited"}'
                if answer == "unlanded":
                    raise g["Unknown"]()        # a timeout before the endpoint took the request
                status, data = endpoint.take(body)
                if cut == "send":
                    os._exit(70)
                if answer == "lost":
                    raise g["Unknown"]()
                if answer == "500":
                    return 500, b"{}"
                if answer in ("no-life", "narrowed", "no-access", "no-refresh") and status == 200:
                    reply = json.loads(data)
                    if answer == "no-life":
                        del reply["expires_in"]
                    elif answer == "narrowed":
                        reply["scope"] = "user:profile"
                    elif answer == "no-access":
                        reply["access_token"] = ""
                    else:
                        del reply["refresh_token"]
                        reply["access_token"] = None
                    data = json.dumps(reply).encode()
                return status, data
        return Fake()

    def renew(self, answer="ok", busy=False, cut=None, now=False):
        """A run of renew in a forked child, cut (os._exit, as a crash) at the step `cut`: its outcome, or "cut"."""
        read, write = os.pipe()
        child = os.fork()
        if child == 0:
            os.close(read)
            g = self.g

            def step(name):
                if name == cut:
                    os._exit(70)
            g["step"] = step
            g["TRANSPORT"] = self.transport(answer, cut)
            try:
                with g["locked_account"](self.account) as dfd:
                    out = g["renew"](self.claude, self.account, dfd, EMAIL, busy, now)
            except g["Refusal"] as r:
                out = "refusal %d" % r.code
            except BaseException as e:      # the child never returns into the test runner
                out = "error " + type(e).__name__
            os.write(write, out.encode())
            os._exit(0)
        os.close(write)
        said = os.read(read, 256).decode()
        os.close(read)
        _, status = os.waitpid(child, 0)
        code = os.waitstatus_to_exitcode(status)
        if code == 70:
            return "cut"
        self.assertEqual(code, 0)
        return said

    def access(self):
        g = self.g
        try:
            with g["locked_account"](self.account) as dfd:
                return g["access"](self.account, dfd, EMAIL)["accessToken"]
        except g["Refusal"] as r:
            return r.code

    def saved(self):
        return json.loads((self.account / "verified-claude.json").read_text())["credential"]

    def test_a_reply_short_of_a_grant_keeps_its_refresh_token(self):
        # A 200 short of a whole grant still carries the only live refresh token: it is saved. No life: a short one
        # (renewed again soon). Scopes without inference: the old ones. No access token: the old one, with a short life.
        self.now += LIFE // 2
        self.assertEqual(self.renew("no-life"), "renewed")
        self.assertEqual(self.saved()["refreshToken"], refresh_of(2))
        self.assertEqual(self.access(), access_of(2))
        self.now += 5 * 60 * 1000                   # half its short life
        self.assertEqual(self.renew("narrowed"), "renewed")
        self.assertEqual(self.saved()["refreshToken"], refresh_of(3))
        self.assertEqual(self.saved()["scopes"], ["user:profile", "user:inference"])
        self.assertEqual(self.access(), access_of(3))
        self.now += LIFE // 2
        self.assertEqual(self.renew("no-access"), "renewed")
        self.assertEqual(self.saved()["refreshToken"], refresh_of(4))
        self.assertEqual(self.saved()["accessToken"], access_of(3))     # the old one kept, with a short life
        self.assertEqual(self.renew(now=True), "renewed")   # a driver refused with it: from the refresh token kept
        self.assertEqual(self.access(), access_of(5))
        self.assertTrue(all(self.endpoint.presented(n) == 1 for n in range(1, 5)))
        # No refresh token and no access token: nothing to keep, the outcome unknown: sent once more, and the spent
        # token is refused (the login is gone); never a third time.
        self.now += LIFE
        self.assertEqual(self.renew("no-refresh"), "deferred")
        self.assertEqual(self.renew(), "interrupted")
        self.assertEqual(self.renew(), "interrupted")
        self.assertEqual(self.endpoint.presented(5), 2)

    def test_now_renews_a_fresh_login_but_not_under_a_turn(self):
        # After a driver's token was refused while the store holds a login: --now renews it though not due, so that
        # a dead login (invalid_grant) is told from a dead access token; never under an open turn.
        self.assertEqual(self.renew(now=True, busy=True), "not-due")
        self.assertEqual(self.renew(now=True), "renewed")
        self.assertEqual(self.access(), access_of(2))
        state = self.endpoint.read()
        state["live"] = []
        self.endpoint.write(state)
        self.assertEqual(self.renew(now=True), "revoked")
        self.assertEqual(self.renew(now=True), "revoked")
        self.assertEqual(self.endpoint.presented(2), 1)

    def test_the_lock_is_waited_for_a_bounded_time(self):
        # Another operation holds the account's lock: access and renew give up (exit 15, ask again), never hang.
        import fcntl
        os.close(os.open(self.account / "verified-claude.lock", os.O_RDWR | os.O_CREAT, 0o600))
        read, write = os.pipe()
        back_read, back_write = os.pipe()
        holder = os.fork()
        if holder == 0:
            fd = os.open(self.account / "verified-claude.lock", os.O_RDWR)
            fcntl.flock(fd, fcntl.LOCK_EX)
            os.write(back_write, b"held")
            os.read(read, 1)
            os._exit(0)
        self.assertEqual(os.read(back_read, 4), b"held")
        tries = []
        self.g["pause"] = lambda: tries.append(1)
        self.assertEqual(self.access(), 15)
        self.assertEqual(len(tries), self.g["LOCK_TRIES"])
        os.write(write, b"x")
        os.waitpid(holder, 0)
        for fd in (read, write, back_read, back_write):
            os.close(fd)
        self.assertEqual(self.access(), access_of(1))

    def test_access_never_renews(self):
        # The cause of the login lost at 09:11 (2026-12-01): a driver's access renewed. Now it reads, never sends.
        self.now = T0 + LIFE
        self.assertEqual(self.access(), 14)
        self.assertEqual(self.endpoint.presented(1), 0)

    def test_renews_at_half_life_and_saves_before_use(self):
        self.assertEqual(self.renew(), "not-due")
        self.now = T0 + LIFE // 2
        self.assertEqual(self.renew(), "renewed")
        self.assertEqual(self.stored(), access_of(2))
        self.assertEqual(self.access(), access_of(2))
        self.assertTrue(self.at_rest())
        self.assertEqual(self.renew(), "not-due")
        self.assertEqual(stat.S_IMODE((self.account / "verified-claude.json").stat().st_mode), 0o600)

    def test_busy_waits_for_the_end(self):
        # A renewal ends the access token a running Claude holds (#409): with a turn open, only at its end.
        self.now = T0 + LIFE // 2
        self.assertEqual(self.renew(busy=True), "not-due")
        self.now = T0 + LIFE - 60 * 1000
        self.assertEqual(self.renew(busy=True), "renewed")

    def test_lost_reply_is_sent_once_more_and_never_a_third_time(self):
        # The login lost at 09:11 (2026-12-01): the refresh token was spent and the reply never saved. An unknown
        # outcome is sent once more (journalled first): here the first request had reached the endpoint, so the resend
        # is refused as spent: interrupted, told once, and never sent a third time.
        self.now = T0 + LIFE // 2
        self.assertEqual(self.renew("lost"), "deferred")
        self.assertEqual(self.access(), access_of(1))      # still within its life: given
        self.assertEqual(self.renew(), "interrupted")
        self.assertEqual(self.renew(), "interrupted")
        self.assertEqual(self.endpoint.presented(1), 2)
        self.now = T0 + LIFE
        self.assertEqual(self.access(), 16)                # ended: sign in to continue
        self.assertEqual(self.renew(), "interrupted")
        self.assertEqual(self.endpoint.presented(1), 2)

    def test_a_request_that_never_landed_is_recovered_by_the_resend(self):
        # The case the resend is for: the first request timed out before the endpoint took it. Giving up would lose a
        # login that was never touched; the resend renews it.
        self.now = T0 + LIFE // 2
        self.assertEqual(self.renew("unlanded"), "deferred")
        self.assertEqual(self.renew(), "renewed")
        self.assertEqual(self.stored(), access_of(2))
        self.assertEqual(self.endpoint.presented(1), 1)
        self.assertTrue(self.at_rest())

    def test_a_resend_whose_outcome_is_unknown_is_the_last(self):
        self.now = T0 + LIFE // 2
        self.assertEqual(self.renew("unlanded"), "deferred")
        self.assertEqual(self.renew("unlanded"), "interrupted")
        self.assertEqual(self.renew(), "interrupted")
        self.assertEqual((self.endpoint.presented(1), self.endpoint.sent(1)), (0, 2))
        # A resend refused for now (429) is the last too: after an unknown outcome, the token is sent once more and
        # never a third time, whatever the answer.
        self.setUp()
        self.now = T0 + LIFE // 2
        self.assertEqual(self.renew("lost"), "deferred")
        self.assertEqual(self.renew("429"), "interrupted")
        self.assertEqual(self.renew(), "interrupted")
        self.assertEqual(self.access(), access_of(1))      # still within its life: given until it ends
        self.assertEqual((self.endpoint.presented(1), self.endpoint.sent(1)), (1, 2))
        self.now = T0 + LIFE
        self.assertEqual(self.access(), 16)

    def test_the_answer_reaches_the_disk_before_its_rename(self):
        # The temporary file and its directory entry are synced before the rename (step store-written): a power loss
        # before the directory's last sync leaves the answer on disk, adopted by the next run, never lost with it.
        g = self.g
        events = []
        real = g["sync"]

        def sync(fd):
            events.append("dir" if stat.S_ISDIR(os.fstat(fd).st_mode) else "file")
            real(fd)
        g["sync"] = sync
        g["step"] = events.append
        g["TRANSPORT"] = self.transport("ok", None)
        self.now = T0 + LIFE // 2
        with g["locked_account"](self.account) as dfd:
            self.assertEqual(g["renew"](self.claude, self.account, dfd, EMAIL, False, False), "renewed")
        at = events.index("store-written")
        self.assertEqual(events[at - 2:at], ["file", "dir"])

    def test_a_sign_in_whose_lock_is_not_free_in_time_is_given_up(self):
        # A sign-in's save waits a bounded time for the account's lock (its own, or the account the login is filed
        # under), then gives up with 13, which the runner reads as an enroll that could not keep its login: the login
        # kept nowhere, nothing told filed.
        g = self.g
        g["ENROLL_LOCK_TRIES"] = g["FILE_LOCK_TRIES"] = 2
        g["pause"] = lambda: None
        other = self.root / "accounts" / "other"
        other.mkdir(mode=0o700)
        scratch = self.account / ".signin"
        scratch.mkdir(mode=0o700)
        grant = {"accessToken": access_of(7), "refreshToken": refresh_of(7), "expiresAt": T0 + LIFE,
                 "scopes": ["user:profile", "user:inference"]}
        before = (self.account / "verified-claude.json").read_bytes()
        for held, hint, email in ((self.account, EMAIL, EMAIL), (other, EMAIL, "other@example.test")):
            with self.subTest(held=held.name):
                fd = os.open(held / "verified-claude.lock", os.O_RDWR | os.O_CREAT, 0o600)
                try:
                    fcntl.flock(fd, fcntl.LOCK_EX)
                    with self.assertRaises(g["Refusal"]) as refused:
                        g["file_login"](scratch, self.account, hint, [("other@example.test", other)], email, grant)
                    self.assertEqual(refused.exception.code, 13)
                finally:
                    os.close(fd)
                self.assertEqual((self.account / "verified-claude.json").read_bytes(), before)
                self.assertFalse((other / "verified-claude.json").exists())
                self.assertFalse((scratch / "signed-in-account").exists())

    def test_a_5xx_is_an_unknown_outcome(self):
        self.now = T0 + LIFE // 2
        self.assertEqual(self.renew("500"), "deferred")
        self.assertEqual(self.renew(), "interrupted")      # spent by the first: refused
        self.assertEqual(self.renew(), "interrupted")
        self.assertEqual(self.endpoint.presented(1), 2)

    def test_never_left_and_refused_defer(self):
        self.now = T0 + LIFE // 2
        self.assertEqual(self.renew("never-left"), "deferred")
        self.assertTrue(self.at_rest())
        self.assertEqual(self.renew("429"), "deferred")
        self.assertTrue(self.at_rest())
        self.assertEqual(self.endpoint.presented(1), 0)
        # A first request refused for now spent nothing (the provider said so): tried again as a first request.
        self.assertEqual(self.renew("429"), "deferred")
        self.assertEqual(self.renew(), "renewed")
        self.assertEqual((self.endpoint.presented(1), self.endpoint.sent(1)), (1, 3))

    def test_invalid_grant_is_revoked_and_never_sent_again(self):
        self.endpoint.write({"live": [], "minted": 1, "presented": {}})
        self.now = T0 + LIFE // 2
        self.assertEqual(self.renew(), "revoked")
        self.assertEqual(self.renew(), "revoked")
        self.assertEqual(self.endpoint.presented(1), 1)
        self.now = T0 + LIFE
        self.assertEqual(self.access(), 12)

    def test_cut_at_every_step(self):
        # A crash at each step, then the next runs: a refresh token is presented at most twice and never after its
        # successor was saved, and the account is renewable after every cut but the one window (the journal
        # committed, no answer on disk), where the one resend decides. A cut after the reply was written to the
        # temporary file keeps that grant.
        expect = {"lock": ["renewed", "not-due"], "journal": ["renewed", "not-due"],
                  "send": ["interrupted", "interrupted"], "reply": ["interrupted", "interrupted"],
                  "store-written": ["renewed", "not-due"], "save": ["not-due", "not-due"]}
        for cut, after in expect.items():
            with self.subTest(cut=cut):
                self.setUp()
                self.now = T0 + LIFE // 2
                self.assertEqual(self.renew(cut=cut), "cut")
                self.assertEqual([self.renew(), self.renew()], after)
                self.assertLessEqual(self.endpoint.presented(1), 2)
                self.assertEqual(self.endpoint.presented(2), 0)
                if after[0] == "renewed" or cut == "save":
                    self.assertEqual(self.stored(), access_of(2))
                    self.assertTrue(self.at_rest())
                else:
                    self.assertEqual(self.stored(), access_of(1))
                self.assertEqual(stat.S_IMODE((self.account / "verified-claude.json").stat().st_mode), 0o600)

    def test_sign_in_clears_an_interrupted_renewal(self):
        self.now = T0 + LIFE // 2
        self.assertEqual(self.renew("lost"), "deferred")
        self.assertEqual(self.renew(), "interrupted")
        g = self.g
        with g["locked_account"](self.account) as dfd:
            g["save"](dfd, self.account, EMAIL, {"accessToken": access_of(9), "refreshToken": refresh_of(9),
                                                 "expiresAt": self.now + LIFE, "scopes": ["user:inference"]}, self.now)
        self.assertEqual(self.renew(), "not-due")    # the journal is of the grant replaced: the new one's guard
        self.assertTrue(self.at_rest())

    def test_journal_holds_no_secret_and_an_older_helper_refuses_it(self):
        # A driver adopted across a swap still runs the helper of its own build (from before the server owned
        # renewal). It reads the journal as its stage of the same login, whose grant is unusable, and refuses: it
        # never sends the journalled refresh token again.
        self.now = T0 + LIFE // 2
        self.assertEqual(self.renew("lost"), "deferred")
        self.assertEqual(self.renew("lost"), "interrupted")
        for path in self.journal().rglob("*"):
            if path.is_file():
                self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o600)
                self.assertNotIn("qzjx", path.read_text())
        # That helper renews only a grant near its end: move the stored grant's end, and the journal's binding with it.
        path = self.account / "verified-claude.json"
        data = json.loads(path.read_text())
        data["credential"]["expiresAt"] = 1
        self.write_private(path, data)
        source = self.journal() / "source.json"
        record = json.loads(source.read_text())
        record["sha256"] = hashlib.sha256(json.dumps(data, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        self.write_private(source, record)
        cli = self.root / "cli"
        cli.write_text("#!" + sys.executable + " -I\nfrom pathlib import Path\n"
                       "Path(%r).write_text('ran')\n" % str(self.root / "cli-ran"))
        cli.chmod(0o700)
        out = subprocess.run([sys.executable, "-I", str(HERE / "legacy_claude_auth.py"), "access", "--claude", str(cli),
                              "--account-dir", str(self.account), "--email", EMAIL], capture_output=True, timeout=30)
        self.assertEqual((out.returncode, out.stdout, out.stderr), (12, b"", b""))
        self.assertFalse((self.root / "cli-ran").exists())

    def test_an_older_helpers_stage_is_adopted(self):
        # A stage an older helper left with its CLI's renewed grant in it: the renewal is taken, not sent again.
        store = json.loads((self.account / "verified-claude.json").read_text())
        stage = self.journal()
        stage.mkdir(mode=0o700)
        (stage / "config").mkdir(mode=0o700)
        key = hashlib.sha256(json.dumps(store, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        self.write_private(stage / "source.json", {"sha256": key})
        self.write_private(stage / "config" / ".credentials.json",
                           {"claudeAiOauth": dict(store["credential"], accessToken=access_of(7), expiresAt=T0 + LIFE)})
        self.assertEqual(self.renew(), "renewed")
        self.assertEqual(self.stored(), access_of(7))
        self.assertEqual(self.endpoint.presented(1), 0)
        self.assertTrue(self.at_rest())

    def test_an_older_helpers_unfinished_stage_is_never_sent_again(self):
        # An older helper (an adopted driver's) cut while its Claude CLI refreshed: its stage holds the stored grant,
        # the outcome unknown. The renewer makes the stage its own journal of a first request, its grant emptied, so
        # that the older helper's next access refuses (12) and never runs its CLI on that refresh token again; the
        # one resend is the renewer's (here the CLI never reached the endpoint, so it renews).
        path = self.account / "verified-claude.json"
        data = json.loads(path.read_text())
        data["credential"]["expiresAt"] = 1          # near its end: the older helper renews it
        del data["obtainedAt"]
        self.write_private(path, data)
        stage = self.journal()
        stage.mkdir(mode=0o700)
        (stage / "config").mkdir(mode=0o700)
        key = hashlib.sha256(json.dumps(data, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        self.write_private(stage / "source.json", {"sha256": key})
        self.write_private(stage / "config" / ".credentials.json", {"claudeAiOauth": data["credential"]})
        self.assertEqual(self.renew(), "deferred")
        self.assertEqual(self.endpoint.presented(1), 0)
        cli = self.root / "cli"
        cli.write_text("#!" + sys.executable + " -I\nfrom pathlib import Path\n"
                       "Path(%r).write_text('ran')\n" % str(self.root / "cli-ran"))
        cli.chmod(0o700)
        out = subprocess.run([sys.executable, "-I", str(HERE / "legacy_claude_auth.py"), "access", "--claude", str(cli),
                              "--account-dir", str(self.account), "--email", EMAIL], capture_output=True, timeout=30)
        self.assertEqual((out.returncode, out.stdout, out.stderr), (12, b"", b""))
        self.assertFalse((self.root / "cli-ran").exists())
        self.assertEqual(self.renew(), "renewed")
        self.assertEqual(self.endpoint.presented(1), 1)

    def test_a_grant_written_before_a_cut_is_kept(self):
        # Cut between the synced temporary file and its rename: the reply is on disk, so the outcome is known and the
        # next run keeps that grant rather than holding the account; never a second request.
        self.now = T0 + LIFE // 2
        self.assertEqual(self.renew(cut="store-written"), "cut")
        self.assertTrue((self.account / ".verified-claude.write").exists())
        self.assertEqual(self.access(), access_of(1))
        self.assertEqual(self.renew(), "renewed")
        self.assertEqual(self.stored(), access_of(2))
        self.assertEqual(self.endpoint.presented(1), 1)
        self.assertEqual(self.endpoint.presented(2), 0)
        self.assertTrue(self.at_rest())
        self.assertFalse((self.account / ".verified-claude.write").exists())

    def test_the_guard_turns_an_older_helper_away(self):
        # At rest the journal is the stored grant's guard: an older helper (an adopted driver's), finding the stored
        # grant near its end, reads the guard as its own stage of that grant, finds no grant in it and refuses (12)
        # without running its Claude CLI: only the server's renewer ever sends a refresh token. Before the guard, it
        # renewed through its CLI beside the server's renewer (2026-12-01).
        self.assertEqual(self.renew(), "not-due")
        self.assertTrue(self.at_rest())
        path = self.account / "verified-claude.json"
        data = json.loads(path.read_text())
        data["credential"]["expiresAt"] = 1
        self.write_private(path, data)
        with self.g["locked_account"](self.account) as dfd:
            self.g["guard"](dfd, data)
        cli = self.root / "cli"
        cli.write_text("#!" + sys.executable + " -I\nfrom pathlib import Path\n"
                       "Path(%r).write_text('ran')\n" % str(self.root / "cli-ran"))
        cli.chmod(0o700)
        out = subprocess.run([sys.executable, "-I", str(HERE / "legacy_claude_auth.py"), "access", "--claude", str(cli),
                              "--account-dir", str(self.account), "--email", EMAIL], capture_output=True, timeout=30)
        self.assertEqual((out.returncode, out.stdout, out.stderr), (12, b"", b""))
        self.assertFalse((self.root / "cli-ran").exists())
        self.assertEqual(self.endpoint.presented(1), 0)
        self.assertTrue(self.at_rest())

    def test_settings_are_read_from_the_cli(self):
        s = self.g["oauth_settings"](self.claude)
        self.assertEqual((s.url, s.client_id), (TOKEN_URL, CLIENT))
        twice = self.root / "twice"
        cli_file(twice, extra=b"{BASE_API_URL:\"https://api.anthropic.com\",TOKEN_URL:\"https://evil.example/v1/oauth/token\"}")
        foreign = self.root / "foreign"
        foreign.write_bytes(b"{BASE_API_URL:\"https://api.anthropic.com\",TOKEN_URL:\"https://evil.example/v1/oauth/token\","
                            b"CLIENT_ID:\"" + CLIENT.encode() + b"\"}")
        for bad in (twice, foreign, self.root / "missing"):
            with self.subTest(bad=bad.name):
                with self.assertRaises(self.g["Refusal"]) as caught:
                    self.g["oauth_settings"](bad)
                self.assertEqual(caught.exception.code, 17)

    def test_no_token_leaks_from_a_run(self):
        # The helper as a process: renew (its endpoint replaced in that process), access, renew. Nothing on stderr, no
        # refresh token on stdout in any form, none in argv; and the process may write no core file.
        self.now = T0 + LIFE // 2
        runner = self.root / "runner.py"
        runner.write_text(
            "import json, os, resource, runpy, sys\n"
            "from pathlib import Path\n"
            "g = runpy.run_path(sys.argv[1])['main'].__globals__\n"
            "g['clock'] = lambda: %d\n"
            "here, where, rest = sys.argv[2], sys.argv[3], sys.argv[4:]\n"
            "sys.path.insert(0, here)\n"
            "sys.argv[1:] = ['-']\n"
            "import claude_auth_renewal_test as t\n"
            "endpoint = t.Endpoint.__new__(t.Endpoint)\n"
            "endpoint.path = Path(where)\n"
            "class T:\n"
            "    def connect(self, url): return object()\n"
            "    def exchange(self, conn, url, body): return endpoint.take(body)\n"
            "g['TRANSPORT'] = T()\n"
            "sys.argv = ['nexus-claude-auth'] + rest\n"
            "try:\n"
            "    g['main']()\n"
            "except g['Refusal'] as e:\n"
            "    sys.exit(e.code)\n"
            "assert resource.getrlimit(resource.RLIMIT_CORE)[0] == 0\n" % self.now)
        outputs = []
        for op in ("renew", "access", "renew"):
            argv = [sys.executable, "-I", str(runner), str(HELPER), str(HERE), str(self.endpoint.path), op,
                    "--claude", str(self.claude), "--account-dir", str(self.account), "--email", EMAIL]
            out = subprocess.run(argv, capture_output=True, timeout=30, cwd=self.root)
            self.assertEqual((out.returncode, out.stderr), (0, b""))
            self.assertNotIn("qzjx", " ".join(argv))
            outputs.append(out.stdout)
        self.assertEqual(outputs, [b"renewed\n", (access_of(2) + "\n").encode(), b"not-due\n"])
        import base64
        for o in outputs:
            self.assertNotIn(access_of(1).encode(), o)     # replaced: the access tokens share a prefix
        for value in (refresh_of(1), refresh_of(2)):
            for o in outputs:
                for i in range(len(value) - 7):
                    run = value[i:i + 8].encode()
                    self.assertNotIn(run, o)
                    self.assertNotIn(run.hex().encode(), o.lower())
                    self.assertNotIn(base64.b64encode(run)[:8], o)


if __name__ == "__main__":
    unittest.main()
