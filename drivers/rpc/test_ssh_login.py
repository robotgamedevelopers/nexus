"""nexus_ssh action login: one command line to a forced-command deploy login, on the AI's own key, through a route only
the launcher gives (broker_tools parse_logins, own_logins, login_route, login_command, login_identity, login_argv;
docs/policy.md "Deploy logins"). Unit tests: no ssh runs, no socket, no network, no real time: ssh's settings and the
runner are fakes."""
import asyncio
import io
import json
import shutil
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import broker_tools

WEB = "web.tailbd3740.ts.net"
VG = "virtualgo.tailbd3740.ts.net"
COMMIT = "0123456789abcdef0123456789abcdef01234567"


def route(ai="stella", name="web", user="web-deploy", host=WEB, alias=None, port=22):
    return {"ai": ai, "alias": alias or f"{user}-{ai}", "host": host, "host_key": host, "name": name, "port": port,
            "user": user}


def value(r):
    """A route as the launcher writes it (nexus_policy.ssh_login_flags)."""
    return json.dumps(r, sort_keys=True, separators=(",", ":"))


def settings_for(r, *, keys=None, **override):
    """What `ssh -G` prints for a route whose alias names the AI's own key (keys: the identity files)."""
    fields = {"user": r["user"], "hostname": r["host"], "port": str(r["port"]), "hostkeyalias": r["host_key"],
              "identitiesonly": "yes", "identityagent": "none", "controlmaster": "false"}
    fields.update(override)
    lines = [f"{k} {v}" for k, v in fields.items()]
    for path in (keys if keys is not None else [f"/Users/person/.ssh/nexus-git-mas/{r['ai']}"]):
        lines.append(f"identityfile {path}")
    return "\n".join(lines) + "\n"


class Fake:
    """The runner and ssh's settings, recorded: nothing runs."""

    def __init__(self, shown=None, answer=(0, b"deployed\n", False)):
        self.shown, self.answer, self.runs, self.asked = shown, answer, [], []

    def settings(self, argv):
        self.asked.append(argv)
        if self.shown is None:
            r = next(r for r in LOGINS if argv[-1] == r["user"] + "@" + r["alias"])
            return settings_for(r)
        return self.shown

    async def runner(self, argv, cwd, timeout=None, stdin=None):
        self.runs.append({"argv": argv, "timeout": timeout, "stdin": stdin.read() if hasattr(stdin, "read") else stdin})
        return self.answer


LOGINS = (route(), route(name="virtualgo", user="vg-deploy", host=VG), route(ai="emma"))


class ParseLogins(unittest.TestCase):
    def test_the_launchers_routes_read_whole(self):
        texts = [value(r) for r in LOGINS[:2]]
        self.assertEqual(broker_tools.parse_logins(texts, login="person"), LOGINS[:2])
        self.assertEqual(broker_tools.parse_logins([], login="person"), ())
        self.assertEqual(broker_tools.parse_logins(None, login="person"), ())

    def test_a_route_that_does_not_read_is_refused(self):
        good = route()
        bad = {
            "not JSON": "{",
            "not an object": "[]",
            "a field short": value({k: v for k, v in good.items() if k != "ai"}),
            "a field more": value({**good, "command": "sh"}),
            "a port as text": value({**good, "port": "22"}),
            "a port out of range": value({**good, "port": 70000}),
            "a host as an option": value({**good, "host": "-oProxyCommand=x"}),
            "an alias with ..": value({**good, "alias": "a..b-stella"}),
            "an alias not naming its AI": value({**good, "alias": "web-deploy-emma"}),
            "an alias that is the host": value({**good, "alias": "web-stella", "host": "web-stella"}),
            "a user that is no login": value({**good, "user": "Web Deploy"}),
            "a name that is no name": value({**good, "name": "Web"}),
        }
        for what, text in bad.items():
            with self.subTest(what):
                with self.assertRaises(ValueError):
                    broker_tools.parse_logins([text], login="person")
        with self.assertRaises(ValueError):
            broker_tools.parse_logins([value(good), value(good)], login="person")

    def test_root_nova_and_the_servers_own_login_are_never_a_deploy_login(self):
        for user in ("root", "nova", "glenn"):
            with self.subTest(user=user):
                with self.assertRaises(ValueError) as said:
                    broker_tools.parse_logins([value(route(user=user))], login="glenn")
                self.assertIn("never a deploy login", str(said.exception))
        # The server's login is this process's when none is named.
        with mock.patch.object(broker_tools, "server_login", lambda: "person"):
            with self.assertRaises(ValueError):
                broker_tools.parse_logins([value(route(user="person"))])
            self.assertEqual(len(broker_tools.parse_logins([value(route())])), 1)


class OwnLogins(unittest.TestCase):
    def test_a_driver_keeps_only_the_routes_of_the_ai_it_serves(self):
        texts = [value(r) for r in LOGINS]
        with mock.patch.object(broker_tools, "server_login", lambda: "person"), \
                mock.patch("sys.stderr", new_callable=io.StringIO) as err:
            mine = broker_tools.own_logins(texts, "stella")
            self.assertEqual(mine, LOGINS[:2])
            self.assertIn("ai=stella tool=nexus_ssh target=web command=login result=dropped: the route is another AI's",
                          err.getvalue())
            self.assertEqual(broker_tools.own_logins(texts, "emma"), LOGINS[2:])
            self.assertEqual(broker_tools.own_logins(texts, "aurora"), ())
            # An AI with no name (no bus name, no tool principal) has none.
            self.assertEqual(broker_tools.own_logins(texts, ""), ())

    def test_the_binding_carries_only_the_ais_own_logins(self):
        from nexus_rpc.driver import broker_binding
        texts = [value(r) for r in LOGINS]
        vault = ("/srv/bin/nexus-secrets", "/srv/vault/emma/work", "/w")
        with mock.patch.object(broker_tools, "server_login", lambda: "person"), mock.patch("sys.stderr"):
            binding = broker_binding("codex", False, "emma", "/w", vault, texts)
        self.assertEqual(binding, {"ai": "emma", "home": "/w", "registry": vault, "logins": LOGINS[2:]})
        # No routes: the binding is what it was; no broker: none.
        self.assertEqual(broker_binding("codex", False, "emma", "/w", vault, []),
                         {"ai": "emma", "home": "/w", "registry": vault})
        self.assertIsNone(broker_binding("grok", False, "emma", "/w", vault, texts))


class LoginCommand(unittest.TestCase):
    def test_the_gates_verbs_read(self):
        for command in ("sites", f"check virtualgo.net {COMMIT}", f"deploy virtualgo.net {COMMIT}", "status",
                        "rollback v1.2.3", "deploy site=a,b:c/d@e+f"):
            self.assertEqual(broker_tools.login_command(command), command)

    def test_anything_but_one_line_of_plain_words_is_refused(self):
        bad = {
            "empty": "", "not text": 7, "none": None,
            "a newline": "sites\ndeploy x y", "a carriage return": "sites\r", "a tab": "check\tx",
            "a control character": "sites\x00", "an escape": "sites\x1b[2J", "a delete": "sites\x7f",
            "non-ASCII": "deploy virtualgo.net café", "a lookalike": "dеploy x y",
            "a line separator": "sites deploy",
            "two spaces": "check  x y", "a leading space": " sites", "a trailing space": "sites ",
            "a semicolon": "sites; sh", "a pipe": "sites | sh", "an and": "sites && sh",
            "a substitution": "deploy $(sh) x", "backquotes": "deploy `sh` x", "a variable": "deploy $HOME x",
            "quotes": "deploy 'x' y", "double quotes": 'deploy "x" y', "a redirect": "sites > /tmp/x",
            "a glob": "deploy * x", "a home": "deploy ~ x", "a backslash": "deploy x\\ y",
            "a comment": "sites #x", "braces": "deploy {a,b} x", "a subshell": "(sh)",
            "over-long": "deploy " + "a" * broker_tools.LOGIN_COMMAND_MOST,
        }
        for what, command in bad.items():
            with self.subTest(what):
                with self.assertRaises(ValueError):
                    broker_tools.login_command(command)
        # At the limit reads; one past it does not.
        most = "a" * broker_tools.LOGIN_COMMAND_MOST
        self.assertEqual(broker_tools.login_command(most), most)


class LoginRoute(unittest.TestCase):
    def test_a_call_names_one_of_its_own_routes(self):
        call = {"action": "login", "host": "web", "login": "web-deploy", "command": "sites"}
        self.assertEqual(broker_tools.login_route(call, LOGINS, "stella"), LOGINS[0])
        self.assertEqual(broker_tools.login_route({**call, "host": WEB}, LOGINS, "stella"), LOGINS[0])
        self.assertEqual(broker_tools.login_route(call, LOGINS, "emma"), LOGINS[2])
        refusals = {
            "a host not routed": ({**call, "host": "mail"}, "stella"),
            "a fleet machine": ({**call, "host": "hetzner2"}, "stella"),
            "the alias as the host": ({**call, "host": "web-deploy-stella"}, "stella"),
            "another login on the host": ({**call, "login": "root"}, "stella"),
            "no login": ({k: v for k, v in call.items() if k != "login"}, "stella"),
            "another AI's route": (call, "aurora"),
            "no AI": (call, ""),
        }
        for what, (arguments, ai) in refusals.items():
            with self.subTest(what):
                with self.assertRaises(ValueError) as said:
                    broker_tools.login_route(arguments, LOGINS, ai)
                self.assertIn("No deploy login", str(said.exception))
        # Emma's refusal names hers alone, never Stella's routes.
        with self.assertRaises(ValueError) as said:
            broker_tools.login_route({**call, "host": "virtualgo", "login": "vg-deploy"}, LOGINS, "emma")
        self.assertIn("Yours: login web-deploy on host web.", str(said.exception))
        # A field a login does not take is named.
        for extra in ("job", "secret", "vaultJob", "remote"):
            with self.assertRaises(ValueError) as said:
                broker_tools.login_route({**call, extra: "x"}, LOGINS, "stella")
            self.assertIn(f"not {extra}", str(said.exception))


class LoginIdentity(unittest.TestCase):
    def test_ssh_must_offer_the_ais_own_key_and_nothing_else(self):
        r = LOGINS[0]
        self.assertIsNone(broker_tools.login_identity(r, settings_for(r)))
        self.assertIsNone(broker_tools.login_identity(r, settings_for(r, keys=["~/.ssh/nexus-git-robot/stella",
                                                                            "/Users/person/.ssh/stella"])))
        refusals = {
            "another AI's key": (settings_for(r, keys=["/Users/person/.ssh/nexus-git-mas/emma"]), "not a file named"),
            "one of them another AI's": (settings_for(r, keys=["~/.ssh/stella", "~/.ssh/emma"]), "not a file named"),
            "ssh's defaults, the person's own": (settings_for(r, keys=["~/.ssh/id_rsa", "~/.ssh/id_ed25519"]),
                                                 "not a file named"),
            "no key": (settings_for(r, keys=[]), "names no key"),
            "a key named for nothing": (settings_for(r, keys=["none"]), "not a file named"),
            "an agent": (settings_for(r, identityagent="/tmp/agent.sock"), "identityagent"),
            "every key": (settings_for(r, identitiesonly="no"), "identitiesonly"),
            "another user": (settings_for(r, user="root"), "user"),
            "another address": (settings_for(r, hostname="evil.example"), "hostname"),
            "another pinned key": (settings_for(r, hostkeyalias="evil.example"), "hostkeyalias"),
            "another port": (settings_for(r, port="2222"), "port"),
            "a PKCS#11 provider": (settings_for(r, pkcs11provider="/usr/lib/opensc.so"), "PKCS#11"),
        }
        for what, (shown, why) in refusals.items():
            with self.subTest(what):
                said = broker_tools.login_identity(r, shown)
                self.assertIsNotNone(said)
                self.assertIn(why, said)

    def test_ssh_settings_are_read_with_the_calls_own_options(self):
        r = LOGINS[0]
        argv = broker_tools.login_argv(r, "sites")
        shown = broker_tools.login_argv(r, "sites", settings=True)
        self.assertEqual(shown, ["/usr/bin/ssh", "-G", *argv[1:-1]])


class LoginArgv(unittest.TestCase):
    def test_the_argv_is_the_lists_address_and_the_ais_alias_with_nothing_shared(self):
        self.assertEqual(broker_tools.login_argv(LOGINS[0], f"deploy virtualgo.net {COMMIT}"), [
            "/usr/bin/ssh", "-T", "-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes",
            "-oForwardAgent=no", "-oForwardX11=no", "-oStrictHostKeyChecking=yes", "-oUpdateHostKeys=no",
            "-oIdentitiesOnly=yes", "-oIdentityAgent=none", "-oPKCS11Provider=none", "-oProxyCommand=none",
            "-oProxyJump=none", "-oControlMaster=no", "-oControlPath=none", "-oPermitLocalCommand=no",
            "-oLogLevel=ERROR", f"-oHostname={WEB}", f"-oHostKeyAlias={WEB}", "-p", "22", "--",
            "web-deploy@web-deploy-stella", f"deploy virtualgo.net {COMMIT}"])

    def test_run_and_copy_never_reach_a_login_alias(self):
        fleet = [("hetzner2", "100.64.0.2"), ("web", "100.64.0.9")]
        with tempfile.TemporaryDirectory() as home:
            for alias in ("web-deploy-stella", "vg-deploy-stella"):
                with self.assertRaises(ValueError):
                    broker_tools.ssh_argv({"action": "run", "host": alias, "command": "sites", "job": "0" * 16}, home,
                                          home, machines=fleet, local=lambda host: False)


class LoginCall(unittest.TestCase):
    def setUp(self):
        self.home = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, self.home)
        self.err = io.StringIO()
        patcher = mock.patch("sys.stderr", self.err)
        patcher.start()
        self.addCleanup(patcher.stop)

    def call(self, arguments, fake, ai="stella", logins=LOGINS, **more):
        return asyncio.run(broker_tools.call("nexus_ssh", arguments, ai=ai, home=str(self.home), registry=None,
                                             runner=fake.runner, logins=logins, settings=fake.settings, **more))

    def test_a_login_sends_the_one_line_and_waits_for_the_gate(self):
        fake = Fake()
        result = self.call({"action": "login", "host": "web", "login": "web-deploy",
                            "command": f"deploy virtualgo.net {COMMIT}"}, fake)
        self.assertFalse(result["isError"], result)
        self.assertEqual(result["content"][0]["text"], "Exit 0\ndeployed\n")
        [run] = fake.runs
        # The command exactly, as the last word, after the AI's own alias: no job script, no shell wrapper.
        self.assertEqual(run["argv"], broker_tools.login_argv(LOGINS[0], f"deploy virtualgo.net {COMMIT}"))
        self.assertNotIn("sh", run["argv"][:-1])
        self.assertNotIn("nexus-job", " ".join(run["argv"]))
        self.assertEqual(run["timeout"], broker_tools.LOGIN_SECONDS)
        self.assertEqual(run["stdin"], b"")
        self.assertEqual(fake.asked, [broker_tools.login_argv(LOGINS[0], "", settings=True)])
        # One line in the log: the login, never the command.
        log = self.err.getvalue()
        self.assertIn("ai=stella tool=nexus_ssh target=web-deploy@web command=login result=exit 0", log)
        self.assertNotIn(COMMIT, log)
        # A gate's refusal is its exit and its words.
        fake = Fake(answer=(1, b"refused: unknown verb\n", False))
        result = self.call({"action": "login", "host": "web", "login": "web-deploy", "command": "sh"}, fake)
        self.assertTrue(result["isError"])
        self.assertEqual(result["content"][0]["text"], "Exit 1\nrefused: unknown verb\n")

    def test_path_is_the_commands_standard_input_from_the_ais_own_directory_only(self):
        (self.home / "release.tar").write_bytes(b"archive")
        fake = Fake()
        result = self.call({"action": "login", "host": "virtualgo", "login": "vg-deploy", "command": "deploy v1",
                            "path": "release.tar", "timeoutSeconds": 1200}, fake)
        self.assertFalse(result["isError"], result)
        self.assertEqual(fake.runs[0]["stdin"], b"archive")
        self.assertEqual(fake.runs[0]["timeout"], 1200)
        outside = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, outside)
        (outside / "secret").write_bytes(b"not the AI's")
        (self.home / "link").symlink_to(outside / "secret")
        (self.home / ".git").mkdir()
        (self.home / ".git" / "config").write_bytes(b"x")
        for path in (str(outside / "secret"), "../" + outside.name + "/secret", "link", ".git/config", "missing",
                     "/etc/passwd", ""):
            with self.subTest(path=path):
                fake = Fake()
                result = self.call({"action": "login", "host": "virtualgo", "login": "vg-deploy",
                                    "command": "deploy v1", "path": path}, fake)
                self.assertTrue(result["isError"], result)
                self.assertEqual(fake.runs, [], "ssh never ran")

    def test_every_refusal_runs_no_ssh(self):
        call = {"action": "login", "host": "web", "login": "web-deploy", "command": "sites"}
        other_key = Fake(shown=settings_for(LOGINS[0], keys=["/Users/person/.ssh/nexus-git-mas/emma"]))
        cases = {
            "another AI's route (its alias and key)": (call, "aurora", LOGINS, Fake(), "No deploy login"),
            "Emma asking for Stella's virtualgo login": ({**call, "host": "virtualgo", "login": "vg-deploy"}, "emma",
                                                         LOGINS, Fake(), "No deploy login"),
            "an unlisted host": ({**call, "host": "mail"}, "stella", LOGINS, Fake(), "No deploy login"),
            "a disabled entry (the launcher gave no route)": ({**call, "host": "virtualgo", "login": "vg-deploy"},
                                                             "stella", LOGINS[:1], Fake(), "No deploy login"),
            "no routes at all": (call, "stella", (), Fake(), "Yours: none"),
            "root": ({**call, "login": "root"}, "stella", LOGINS, Fake(), "No deploy login"),
            "nova": ({**call, "login": "nova"}, "stella", LOGINS, Fake(), "No deploy login"),
            "the person's login": ({**call, "login": "glenn"}, "stella", LOGINS, Fake(), "No deploy login"),
            "a newline": ({**call, "command": "sites\nsh"}, "stella", LOGINS, Fake(), "one space apart"),
            "non-ASCII": ({**call, "command": "sités"}, "stella", LOGINS, Fake(), "one space apart"),
            "over-long": ({**call, "command": "a" * 1025}, "stella", LOGINS, Fake(), "at most 1024"),
            "a key not the AI's": (call, "stella", LOGINS, other_key, "not set up for you"),
            "a job field": ({**call, "job": "0" * 16}, "stella", LOGINS, Fake(), "not job"),
            "a bad timeout": ({**call, "timeoutSeconds": "9"}, "stella", LOGINS, Fake(), "timeoutSeconds"),
        }
        for what, (arguments, ai, logins, fake, why) in cases.items():
            with self.subTest(what):
                result = self.call(arguments, fake, ai=ai, logins=logins)
                self.assertTrue(result["isError"], result)
                self.assertIn(why, result["content"][0]["text"])
                self.assertEqual(fake.runs, [])
        self.assertIn("command=login result=refused", self.err.getvalue())
        # A run or a copy that names a login is refused: login is for action login only.
        fake = Fake()
        result = self.call({"action": "run", "host": "hetzner2", "command": "uptime", "login": "web-deploy"}, fake)
        self.assertTrue(result["isError"])
        self.assertIn("login is for action login only", result["content"][0]["text"])

    def test_a_login_that_runs_out_says_so_with_its_limit(self):
        fake = Fake(answer=(None, b"", False))
        result = self.call({"action": "login", "host": "web", "login": "web-deploy", "command": "sites",
                            "timeoutSeconds": 5}, fake)
        self.assertTrue(result["isError"])
        self.assertIn("Timed out after 5 s (the limit)", result["content"][0]["text"])
        self.assertIn("command=login result=timeout", self.err.getvalue())

    def test_the_claude_drivers_way_in_carries_the_routes_and_keeps_the_ais_own(self):
        seen = {}

        async def call_tool(name, arguments, **kwargs):
            seen.update(kwargs)
            return {"content": [{"type": "text", "text": "ok"}], "isError": False}

        request = {"name": "nexus_ssh", "arguments": {"action": "login"}, "ai": "emma", "home": str(self.home),
                   "registry": None, "logins": [value(r) for r in LOGINS]}
        out = io.StringIO()
        with mock.patch.object(broker_tools, "server_login", lambda: "person"):
            broker_tools.mcp_call(io.BytesIO(json.dumps(request).encode()), out, call_tool=call_tool)
            self.assertEqual(seen["logins"], LOGINS[2:])
            for bad in ("not a list", [7], ["{"], [value(route(user="person"))]):
                out = io.StringIO()
                broker_tools.mcp_call(io.BytesIO(json.dumps({**request, "logins": bad}).encode()), out,
                                      call_tool=call_tool)
                self.assertTrue(json.loads(out.getvalue())["isError"], bad)


if __name__ == "__main__":
    unittest.main()
