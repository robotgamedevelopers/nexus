"""Exercise the staged Nexus helper with only temporary synthetic credentials and a fake Claude."""
import hashlib
import json
import os
from pathlib import Path
import socket
import stat
import subprocess
import sys
import tempfile
import time
import unittest

HELPER = Path(sys.argv.pop(1)).resolve()
EMAIL = "work@example.test"

CLI = '''#!/usr/bin/python3 -I
import json, os, subprocess, sys, time
from pathlib import Path
cfg = Path(os.environ["CLAUDE_CONFIG_DIR"])
assert Path.home() == cfg.parent and cfg.parent.resolve() == Path.cwd()
assert not any(x in os.environ for x in ["ANTHROPIC_API_KEY", "CLAUDE_CODE_OAUTH_TOKEN", "HTTP_PROXY", "ANTHROPIC_BASE_URL"])
mode = Path(sys.argv[0]).name
credentials = cfg / ".credentials.json"
if sys.argv[1:3] == ["auth", "login"]:
    assert sys.argv[3:5] == ["--claudeai", "--email"] and "NEXUS_SIGNIN_FLOW" in os.environ
    assert not credentials.exists()
    if mode == "isolation":
        result = subprocess.run([os.environ["BROWSER"], "https://example.test/synthetic-login"], check=False)
        assert result.returncode == 0
        if sys.platform == "darwin":
            for verb, code in [("find-generic-password",44), ("delete-generic-password",44),
                               ("add-generic-password",1), ("-i",1)]:
                assert subprocess.run(["security",verb]).returncode == code
            try:
                (cfg.parents[3] / "other" / "sentinel").read_bytes()
            except PermissionError:
                pass
            else:
                raise AssertionError("The login read another account")
    with credentials.open("w") as f:
        json.dump({"claudeAiOauth":{"accessToken":"fake-access","refreshToken":"fake-refresh","expiresAt":int(time.time()*1000)+2400000,"scopes":["user:profile","user:inference"]}}, f)
    credentials.chmod(0o600)
    (cfg / "account").write_text(mode)
elif sys.argv[1:] == ["auth","status","--json"]:
    assert (cfg / "account").read_text() == mode
    profile = {"loggedIn":True,"authMethod":"claude.ai","apiProvider":"firstParty","email":"work@example.test"}
    if mode == "wrong": profile["email"] = "other@example.test"
    if mode == "absent": profile["email"] = None
    if mode == "bearer": profile["authMethod"] = "oauth_token"
    if mode == "external": profile["apiProvider"] = "bedrock"
    if mode == "badgrant": credentials.write_text("{}")
    print(json.dumps(profile))
else:
    events = [json.loads(x) for x in sys.stdin]
    assert [x["type"] for x in events] == ["control_request", "control_request"]
    assert [x["request"]["subtype"] for x in events] == ["initialize", "get_usage"]
    data = json.loads(credentials.read_text())
    grant = data["claudeAiOauth"]
    if mode != "outage":
        grant.update(accessToken="rotated-access",refreshToken="rotated-refresh", expiresAt=int(time.time()*1000)+2800000)
        credentials.write_text(json.dumps(data))
'''


class Helper(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.account = self.root / "accounts" / "work"
        self.scratch = self.account / ".signin"
        self.scratch.mkdir(parents=True, mode=0o700)
        self.account.chmod(0o700)
        self.path = self.account / "verified-claude.json"
        self.env = {"CLAUDE_CONFIG_DIR": str(self.scratch), "BROWSER": "/usr/bin/true",
                    "NEXUS_SIGNIN_SOCKET": str(self.root / "socket"), "NEXUS_SIGNIN_FLOW":"fixture",
                    "ANTHROPIC_API_KEY":"synthetic-no", "HTTP_PROXY":"synthetic-no"}
        self.env["TMPDIR"] = str(self.root)

    def call(self, op, mode="match", email=EMAIL, account=None, timeout=30, file=()):
        cli = self.root / mode
        cli.write_text(CLI.replace("/usr/bin/python3", sys.executable, 1))
        cli.chmod(0o700)
        filed = [x for pair in file for x in ("--file", pair)]
        return subprocess.run([str(HELPER),op,"--claude",str(cli),"--account-dir",str(account or self.account),
                               "--email",email,*filed], capture_output=True, env=self.env, timeout=timeout)

    def other_account(self, name="other"):
        other = self.account.parent / name
        other.mkdir(mode=0o700)
        other.chmod(0o700)
        return other

    def test_a_login_for_another_account_is_kept_under_that_account(self):
        # Glenn, 2026-12-01: "nexus says 'sign in with this account', i go to the browser and sign in to that account.
        # the end." and "Stop with the silly cross-account shit.": the person signed in as another account nexus
        # knows. Nothing is refused: the login is that account's, saved there, and the runner is told which.
        other = self.other_account()
        out = self.call("enroll","wrong",file=["OTHER@example.test=" + str(other)])
        self.assertEqual((out.returncode,out.stdout,out.stderr),(0,b"",b""))
        store = json.loads((other / "verified-claude.json").read_bytes())
        self.assertEqual(store["email"], "other@example.test")
        self.assertEqual(stat.S_IMODE((other / "verified-claude.json").stat().st_mode),0o600)
        # The account the sign-in was started for holds nothing of it.
        self.assertFalse(self.path.exists())
        self.assertEqual((self.scratch / "signed-in-account").read_bytes(), b"other\n")
        self.assertEqual((self.scratch / "signed-in-email").read_bytes(), b"other@example.test\n")
        self.assertEqual(stat.S_IMODE((self.scratch / "signed-in-account").stat().st_mode), 0o600)
        # The login is read as the account it is, and only as that one.
        self.assertEqual(self.call("access",email="other@example.test",account=other).stdout,b"fake-access\n")
        self.assertEqual(self.call("access").returncode,12)

    def test_a_login_for_another_account_keeps_what_the_asked_account_had(self):
        self.assertEqual(self.call("enroll").returncode,0)
        prior = self.path.read_bytes()
        other = self.other_account()
        self.assertEqual(self.call("enroll","wrong",file=["other@example.test=" + str(other)]).returncode,0)
        self.assertEqual(self.path.read_bytes(), prior)
        self.assertEqual(json.loads((other / "verified-claude.json").read_bytes())["email"], "other@example.test")

    def test_a_login_for_no_account_here_is_refused_by_name(self):
        # Another account's directory is never written for an email that is not its own, and one outside this
        # accounts directory is never written at all.
        other = self.other_account()
        outside = self.root / "elsewhere"
        outside.mkdir(mode=0o700)
        for file in (["third@example.test=" + str(other)], ["other@example.test=" + str(outside)], []):
            with self.subTest(file=file):
                out = self.call("enroll","wrong",file=file)
                self.assertEqual((out.returncode,out.stdout,out.stderr),(11,b"",b""))
                self.assertEqual(list(other.iterdir()), [])
                self.assertEqual(list(outside.iterdir()), [])
                self.assertFalse(self.path.exists())
                self.assertEqual((self.scratch / "signed-in-email").read_bytes(), b"other@example.test\n")
                self.assertFalse((self.scratch / "signed-in-account").exists())

    def test_the_filed_line_is_fresh_each_login(self):
        other = self.other_account()
        self.assertEqual(self.call("enroll","wrong",file=["other@example.test=" + str(other)]).returncode,0)
        self.assertTrue((self.scratch / "signed-in-account").exists())
        self.assertEqual(self.call("enroll").returncode,0)
        self.assertEqual(list(self.scratch.iterdir()), [])

    def test_subscription_windows(self):
        import runpy
        windows = runpy.run_path(str(HELPER))["included_windows"]
        scoped = {"kind": "weekly_scoped", "scope": {"model": {"display_name": "Fable"}},
                  "is_active": False, "percent": 11}
        self.assertEqual(windows({"seven_day": {"utilization": 27}, "limits": [scoped]}), (27, 11, -1))
        self.assertEqual(windows({"limits": [dict(scoped, percent=0)]}), (-1, 0, -1))
        self.assertEqual(windows({"seven_day": {"utilization": 100}}), (100, -1, -1))
        self.assertEqual(windows({"limits": [dict(scoped, percent=101)]}), (-1, -1, -1))

    def test_usage_reading_is_five_numbers(self):
        # What a usage lookup prints for the credits check at a switch of account (Glenn, 2026-12-01): the three
        # percentages, whether extra usage is on, and the reset time of a used-up window as a number, and nothing else
        # of the answer. Made-up answers; nothing reaches the network.
        import runpy
        helper = runpy.run_path(str(HELPER))
        reading, instant = helper["usage_reading"], helper["reset_instant"]
        # Nothing used up: no reset time, whatever the answer carries.
        self.assertEqual(reading({"seven_day": {"utilization": 27, "resets_at": "2026-12-05T10:00:00+00:00"},
                                  "five_hour": {"utilization": 3, "resets_at": 1796090400}}), (27, -1, 3, 0, 0))
        # The five-hour window used up: its reset, from an ISO instant or a number of seconds.
        self.assertEqual(reading({"seven_day": {"utilization": 40},
                                  "five_hour": {"utilization": 100, "resets_at": "2026-12-01T18:00:00Z"}}),
                         (40, -1, 100, 0, 1796148000))
        self.assertEqual(reading({"five_hour": {"utilization": 100, "resets_at": 1796090400}}),
                         (-1, -1, 100, 0, 1796090400))
        # Both used up: the later reset is when the credits come back.
        self.assertEqual(reading({"seven_day": {"utilization": 100, "resets_at": "2026-12-05T10:00:00.123456789+00:00"},
                                  "five_hour": {"utilization": 100, "resets_at": "2026-12-01T18:00:00+00:00"}}),
                         (100, -1, 100, 0, 1796464801))
        # Used up with no time, or one that is no time: 0, so no "Resets at" line is drawn.
        for at in (None, "soon", "", -5, 0, True, [1796090400], {"at": 1}, float("nan"), 2 ** 60, "9" * 80):
            with self.subTest(at=at):
                self.assertEqual(reading({"five_hour": {"utilization": 100, "resets_at": at}}), (-1, -1, 100, 0, 0))
        # Extra usage on: said, so nothing is claimed of the credits. Only True is on.
        self.assertEqual(reading({"five_hour": {"utilization": 100}, "extra_usage": {"is_enabled": True}})[3], 1)
        for extra in (None, {}, {"is_enabled": False}, {"is_enabled": "yes"}, {"is_enabled": 1}, "on"):
            with self.subTest(extra=extra):
                self.assertEqual(reading({"five_hour": {"utilization": 100}, "extra_usage": extra})[3], 0)
        # A Fable-only limit is a model limit: it gives no reset.
        scoped = {"kind": "weekly_scoped", "scope": {"model": {"display_name": "Fable"}}, "percent": 100,
                  "resets_at": 1796090400}
        self.assertEqual(reading({"seven_day": {"utilization": 10}, "limits": [scoped]}), (10, 100, -1, 0, 0))
        # The weekly limit as a `limits` row.
        self.assertEqual(reading({"limits": [{"kind": "weekly_all", "percent": 100, "resets_at": 1796090400}]}),
                         (100, -1, -1, 0, 1796090400))
        self.assertEqual(instant("2026-12-01T18:00:00"), 1796148000)    # no zone reads as UTC
        # Only whole numbers leave the helper.
        for value in reading({"seven_day": {"utilization": 99.5, "resets_at": 1796090400.25},
                              "five_hour": {"utilization": 100, "resets_at": 1796090400.25}}):
            self.assertIs(type(value), int)

    def test_enroll(self):
        out = self.call("enroll",email="WORK@example.test")
        self.assertEqual((out.returncode,out.stdout,out.stderr),(0,b"",b""))
        self.assertEqual(stat.S_IMODE(self.path.stat().st_mode),0o600)
        self.assertEqual(self.call("access").stdout,b"fake-access\n")
        self.assertEqual(self.call("access",email="else@example.test").returncode,11)
        self.assertEqual(json.loads(self.path.read_bytes())["email"], EMAIL)

    def test_browser_handoff_is_private(self):
        # Place the opener and socket beside accounts/, like the sign-in runner. Capture its handoff locally.
        target = self.root / "signin-bin" / "open"
        target.parent.mkdir()
        target.write_text("#!" + sys.executable + " -I\n" +
                          "import os, socket, sys\n" +
                          "with socket.socket(socket.AF_UNIX) as sock:\n" +
                          "    sock.connect(os.environ['NEXUS_SIGNIN_SOCKET'])\n" +
                          "    sock.sendall((os.environ['NEXUS_SIGNIN_FLOW'] + ' ' + sys.argv[1]).encode())\n")
        target.chmod(0o700)
        self.env["BROWSER"] = str(target)
        sentinel = self.account.parent / "other" / "sentinel"
        sentinel.parent.mkdir(mode=0o700)
        sentinel.write_text("synthetic-only")
        with socket.socket(socket.AF_UNIX) as listener:
            listener.settimeout(3)
            listener.bind(self.env["NEXUS_SIGNIN_SOCKET"])
            listener.listen(1)
            result = self.call("enroll", "isolation")
            self.assertEqual((result.returncode, result.stdout, result.stderr), (0, b"", b""))
            client, _ = listener.accept()
            with client:
                self.assertEqual(client.recv(1024), b"fixture https://example.test/synthetic-login")

    def test_rejection_preserves_existing(self):
        self.assertEqual(self.call("enroll").returncode,0)
        prior = self.path.read_bytes()
        for mode,code in (("wrong",11),("absent",12),("bearer",12),("external",12),("badgrant",12)):
            with self.subTest(mode=mode):
                fail = self.call("enroll",mode)
                self.assertEqual((fail.returncode,fail.stdout,fail.stderr),(code,b"",b""))
                self.assertEqual(self.path.read_bytes(), prior)
                told = self.scratch / "signed-in-email"
                if mode == "wrong":
                    # The one line the runner reads: the email Claude reported, nothing else of its output.
                    self.assertEqual(told.read_bytes(), b"other@example.test\n")
                    self.assertEqual(stat.S_IMODE(told.stat().st_mode), 0o600)
                    told.unlink()
                self.assertEqual(list(self.scratch.iterdir()), [])

    def test_wrong_email_line_is_fresh_each_login(self):
        # A line left from an earlier refusal never outlives the next login, and a matching login writes none.
        self.assertEqual(self.call("enroll","wrong").returncode,11)
        self.assertTrue((self.scratch / "signed-in-email").exists())
        self.assertEqual(self.call("enroll").returncode,0)
        self.assertEqual(list(self.scratch.iterdir()), [])

    def test_legacy_file_is_not_evidence(self):
        (self.account / "oauth-token").write_text("legacy-opaque-token")
        self.assertEqual(self.call("access").returncode,12)
        self.assertEqual(self.call("enroll","wrong").returncode,11)
        self.assertFalse(self.path.exists())

    def test_access_renews_with_native_client(self):
        self.assertEqual(self.call("enroll").returncode,0)
        data = json.loads(self.path.read_text())
        data["credential"]["expiresAt"] = 1
        self.path.write_text(json.dumps(data))
        self.assertEqual(self.call("access","outage").returncode,13)
        self.assertEqual(self.call("access").stdout,b"rotated-access\n")
        self.assertEqual(json.loads(self.path.read_text())["credential"]["refreshToken"],"rotated-refresh")

    def test_usage_never_renews_the_login(self):
        # A renewal ends the access token it replaces (the login service revokes it), and a running Claude holds only
        # that token, on a descriptor, with no refresh grant of its own. Reading usage near the token's end therefore
        # must not renew: only access does, for the driver, which then starts Claude again on the new token. The
        # usage query is replaced here, in this process, so that nothing reaches the network.
        import contextlib, io, runpy
        self.assertEqual(self.call("enroll").returncode,0)
        data = json.loads(self.path.read_text())
        data["credential"]["expiresAt"] = int(time.time()*1000) + 120000    # in the renewal window, still good
        self.path.write_text(json.dumps(data))
        before = self.path.read_bytes()
        cli = self.root / "match"
        cli.write_text(CLI.replace("/usr/bin/python3", sys.executable, 1))
        cli.chmod(0o700)
        helper = runpy.run_path(str(HELPER))["main"].__globals__
        read = []
        helper["subscription_usage"] = lambda bearer: read.append(bearer) or (1, 2, 3)
        argv, mask = sys.argv, os.umask(0o077)
        sys.argv = [str(HELPER), "usage", "--claude", str(cli), "--account-dir", str(self.account), "--email", EMAIL]
        try:
            with contextlib.redirect_stdout(io.StringIO()) as out:
                helper["main"]()
        finally:
            sys.argv = argv
            os.umask(mask)
        self.assertEqual(self.path.read_bytes(), before, "reading usage renewed the login")
        self.assertEqual((read, out.getvalue()), (["fake-access"], "1 2 3\n"))
        # The driver's access renews it.
        self.assertEqual(self.call("access").stdout, b"rotated-access\n")

    def test_can_recover_native_refresh_after_interruption(self):
        self.assertEqual(self.call("enroll").returncode,0)
        store = json.loads(self.path.read_text())
        store["credential"]["expiresAt"] = 1
        self.path.write_text(json.dumps(store))
        stage = self.account/".verified-claude-renew"
        stage.mkdir(mode=0o700)
        (stage/"config").mkdir(mode=0o700)
        signature = hashlib.sha256(json.dumps(store,sort_keys=True,separators=(",",":")).encode()).hexdigest()
        marker = stage/"source.json"
        marker.write_text(json.dumps({"sha256":signature}))
        marker.chmod(0o600)
        file = stage/"config"/".credentials.json"
        file.write_text(json.dumps({"claudeAiOauth":dict(store["credential"],accessToken="recovered",expiresAt=time.time()*1000+900000)}))
        file.chmod(0o600)
        self.assertEqual(self.call("access","outage").stdout,b"recovered\n")
        self.assertFalse(stage.exists())

    def test_different_account_and_hardlink(self):
        self.assertEqual(self.call("enroll").returncode,0)
        elsewhere = self.root/"accounts"/"other"
        elsewhere.mkdir(mode=0o700)
        self.assertEqual(self.call("access",account=elsewhere).returncode,12)
        os.link(self.path, elsewhere/self.path.name)
        self.assertEqual(self.call("access").returncode,13)


if __name__ == "__main__":
    unittest.main()
