"""nexus_ssh action login: one command line to a forced-command deploy login, on the AI's own key, through a route only
the launcher gives (broker_tools parse_logins, own_logins, login_route, login_command, check_files, login_argv,
login_plan; docs/policy.md "Deploy logins"). Unit tests: no connection is made, no socket, no network, no real time.
The runner is a fake; the one real program is `ssh -G`, which reads settings and connects nowhere."""
import asyncio
import ast
import io
import json
import os
import shutil
import socket
import stat
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import broker_tools

WEB = "web.tailbd3740.ts.net"
VG = "virtualgo.tailbd3740.ts.net"
COMMIT = "0123456789abcdef0123456789abcdef01234567"


def tmpdir(test):
    folder = Path(tempfile.mkdtemp()).resolve()
    test.addCleanup(shutil.rmtree, folder)
    return folder


def route(ai="stella", name="web", user="web-deploy", host=WEB, port=22, home=None):
    key, known_hosts = broker_tools.login_files(ai, home)
    return {"ai": ai, "host": host, "host_key": host, "key": key, "known_hosts": known_hosts, "name": name,
            "port": port, "user": user}


def value(r):
    """A route as the launcher writes it (nexus_policy.ssh_login_flags)."""
    return json.dumps(r, sort_keys=True, separators=(",", ":"))


def server_home(test, ais=("stella", "emma")):
    """A stand-in for the server login's home: each AI's key (0600) and the known_hosts file."""
    home = tmpdir(test)
    keys = home / ".ssh" / "nexus-git-mas"
    keys.mkdir(parents=True)
    for ai in ais:
        (keys / ai).write_text(f"{ai}'s private key")
        (keys / ai).chmod(0o600)
    (home / ".ssh" / "known_hosts").write_text(f"{WEB} ssh-ed25519 AAAA\n")
    return home


class Fake:
    """The runner, recorded: nothing runs. `during` is called as the command starts (a race's other side)."""

    def __init__(self, answer=(0, b"deployed\n", False), during=None):
        self.answer, self.during, self.runs = answer, during, []

    async def runner(self, argv, cwd, timeout=None, stdin=None):
        if self.during:
            self.during(argv, cwd)
        self.runs.append({"argv": argv, "cwd": cwd, "timeout": timeout,
                          "stdin": stdin.read() if hasattr(stdin, "read") else stdin})
        return self.answer


def nowhere(host):
    return False


class Hermetic(unittest.TestCase):
    """Each test sees none of the environment's wall (NEXUS_WALL_*), which in_places and workdir read, whatever runs
    the tests, and changes no environment beyond itself."""

    def setUp(self):
        patcher = mock.patch.dict(os.environ)
        patcher.start()
        self.addCleanup(patcher.stop)
        for name in [n for n in os.environ if n.startswith("NEXUS_WALL_")]:
            del os.environ[name]


class ParseLogins(Hermetic):
    def test_the_launchers_routes_read_whole(self):
        logins = (route(), route(name="virtualgo", user="vg-deploy", host=VG))
        self.assertEqual(broker_tools.parse_logins([value(r) for r in logins], login="person"), logins)
        self.assertEqual(broker_tools.parse_logins([], login="person"), ())
        self.assertEqual(broker_tools.parse_logins(None, login="person"), ())

    def test_a_route_that_does_not_read_is_refused(self):
        good = route()
        bad = {
            "not JSON": "{",
            "not an object": "[]",
            "a field short": value({k: v for k, v in good.items() if k != "ai"}),
            "a field more": value({**good, "alias": "web-deploy-stella"}),
            "a port as text": value({**good, "port": "22"}),
            "a port out of range": value({**good, "port": 70000}),
            "a host as an option": value({**good, "host": "-oProxyCommand=x"}),
            "a host with ..": value({**good, "host": "a..b"}),
            "a user that is no login": value({**good, "user": "Web Deploy"}),
            "a name that is no name": value({**good, "name": "Web"}),
        }
        for what, text in bad.items():
            with self.subTest(what):
                with self.assertRaises(ValueError):
                    broker_tools.parse_logins([text], login="person")
        with self.assertRaises(ValueError):
            broker_tools.parse_logins([value(good), value(good)], login="person")

    def test_the_key_and_known_hosts_are_exactly_the_ais_own_derived_ones(self):
        # MED 3 of the review: a file merely named <ai> anywhere is not the AI's key; only the launcher's derivation is.
        home = broker_tools.server_home()
        good = route()
        bad = {
            "another AI's key": {**good, "key": broker_tools.login_files("emma")[0]},
            "a file named for the AI elsewhere": {**good, "key": os.path.join(home, ".ssh", "stella")},
            "the person's own key": {**good, "key": os.path.join(home, ".ssh", "id_ed25519")},
            "another home": {**good, "key": "/home/other/.ssh/nexus-git-mas/stella"},
            "a path through ..": {**good, "key": os.path.join(home, ".ssh", "x", "..", "nexus-git-mas", "stella")},
            "another known_hosts": {**good, "known_hosts": "/tmp/known_hosts"},
        }
        for what, r in bad.items():
            with self.subTest(what):
                with self.assertRaises(ValueError) as said:
                    broker_tools.parse_logins([value(r)], login="person")
                self.assertIn("is not stella's own", str(said.exception))
        # The derivation: the server login's home (from its uid, never HOME) and the AI's name alone.
        with mock.patch.dict(os.environ, {"HOME": "/tmp/elsewhere"}):
            self.assertEqual(broker_tools.login_files("stella"),
                             (os.path.join(home, ".ssh", "nexus-git-mas", "stella"),
                              os.path.join(home, ".ssh", "known_hosts")))
        self.assertEqual(broker_tools.parse_logins([value(route(home="/srv/h"))], login="person", home="/srv/h"),
                         (route(home="/srv/h"),))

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


class OwnLogins(Hermetic):
    def test_a_driver_keeps_only_the_routes_of_the_ai_it_serves(self):
        logins = (route(), route(name="virtualgo", user="vg-deploy", host=VG), route(ai="emma"))
        texts = [value(r) for r in logins]
        with mock.patch.object(broker_tools, "server_login", lambda: "person"), \
                mock.patch("sys.stderr", new_callable=io.StringIO) as err:
            self.assertEqual(broker_tools.own_logins(texts, "stella"), logins[:2])
            self.assertIn("ai=stella tool=nexus_ssh target=web command=login result=dropped: the route is another AI's",
                          err.getvalue())
            self.assertEqual(broker_tools.own_logins(texts, "emma"), logins[2:])
            self.assertEqual(broker_tools.own_logins(texts, "aurora"), ())
            # An AI with no name (no bus name, no tool principal) has none.
            self.assertEqual(broker_tools.own_logins(texts, ""), ())

    def test_the_binding_carries_only_the_ais_own_logins(self):
        from nexus_rpc.driver import broker_binding
        texts = [value(route()), value(route(ai="emma"))]
        vault = ("/srv/bin/nexus-secrets", "/srv/vault/emma/work", "/w")
        with mock.patch.object(broker_tools, "server_login", lambda: "person"), mock.patch("sys.stderr"):
            binding = broker_binding("codex", False, "emma", "/w", vault, texts)
        self.assertEqual(binding, {"ai": "emma", "home": "/w", "registry": vault, "logins": (route(ai="emma"),)})
        self.assertEqual(broker_binding("codex", False, "emma", "/w", vault, []),
                         {"ai": "emma", "home": "/w", "registry": vault})
        self.assertIsNone(broker_binding("grok", False, "emma", "/w", vault, texts))


class LoginCommand(Hermetic):
    def test_the_gates_verbs_read(self):
        for command in ("sites", f"check virtualgo.net {COMMIT}", f"deploy virtualgo.net {COMMIT}", "status",
                        "rollback v1.2.3", "deploy site=a,b:c/d@e+f", "deploy a/b...c x",
                        # vg-deploy-gate's grammar: a verb, then --staging, then the archive's sha256.
                        "status --staging", f"deploy --staging {'f' * 64}", "rollback --staging"):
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
            "a comment": "sites #x", "braces": "deploy {a,b} x", "a subshell": "(sh)", "a percent": "deploy %x y",
            # LOW 6 of the review: nothing a gate or a program could read as an option, and no path outside.
            "an option": "deploy -oProxyCommand=x y", "a short flag": "status -s", "a bare dash": "deploy - x",
            "a long flag with a value": "deploy --staging=yes x", "a bare --": "deploy -- x",
            "a long flag in capitals": "deploy --Staging x", "three dashes": "deploy ---staging x",
            "a leading =": "deploy =x y", "a leading @": "deploy @x y", "a leading +": "deploy +x y",
            "an absolute path": "deploy /etc/passwd y", "a root": "deploy / y", "a leading dot": "deploy .x y",
            "a leading colon": "deploy :x y", "a first word as an option": "-h", "a .. segment": "deploy ../x y",
            "a .. inside": "deploy a/../b y", "a bare ..": "deploy .. y", "a trailing ..": "deploy a/.. y",
            "over-long": "deploy " + "a" * broker_tools.LOGIN_COMMAND_MOST,
        }
        for what, command in bad.items():
            with self.subTest(what):
                with self.assertRaises(ValueError):
                    broker_tools.login_command(command)
        most = "a" * broker_tools.LOGIN_COMMAND_MOST
        self.assertEqual(broker_tools.login_command(most), most)


class LoginRoute(Hermetic):
    def test_a_call_names_one_of_its_own_routes(self):
        logins = (route(), route(name="virtualgo", user="vg-deploy", host=VG), route(ai="emma"))
        call = {"action": "login", "host": "web", "login": "web-deploy", "command": "sites"}
        self.assertEqual(broker_tools.login_route(call, logins, "stella"), logins[0])
        self.assertEqual(broker_tools.login_route({**call, "host": WEB}, logins, "stella"), logins[0])
        self.assertEqual(broker_tools.login_route(call, logins, "emma"), logins[2])
        refusals = {
            "a host not routed": ({**call, "host": "mail"}, "stella"),
            "a fleet machine": ({**call, "host": "hetzner2"}, "stella"),
            "another login on the host": ({**call, "login": "root"}, "stella"),
            "no login": ({k: v for k, v in call.items() if k != "login"}, "stella"),
            "another AI's route": (call, "aurora"),
            "no AI": (call, ""),
        }
        for what, (arguments, ai) in refusals.items():
            with self.subTest(what):
                with self.assertRaises(ValueError) as said:
                    broker_tools.login_route(arguments, logins, ai)
                self.assertIn("No deploy login", str(said.exception))
        with self.assertRaises(ValueError) as said:
            broker_tools.login_route({**call, "host": "virtualgo", "login": "vg-deploy"}, logins, "emma")
        self.assertIn("Yours: login web-deploy on host web.", str(said.exception))
        for extra in ("job", "secret", "vaultJob", "remote"):
            with self.assertRaises(ValueError) as said:
                broker_tools.login_route({**call, extra: "x"}, logins, "stella")
            self.assertIn(f"not {extra}", str(said.exception))


class CheckFiles(Hermetic):
    def test_the_key_and_known_hosts_are_this_logins_own_files_with_no_link(self):
        home = server_home(self)
        good = route(home=str(home))
        self.assertIsNone(broker_tools.check_files(good))
        key = Path(good["key"])
        elsewhere = tmpdir(self)
        (elsewhere / "stella").write_text("the person's key")
        (elsewhere / "stella").chmod(0o600)
        cases = {}
        # A link in place of the key, to another AI's key or the person's.
        linked = server_home(self)
        (linked / ".ssh/nexus-git-mas/stella").unlink()
        (linked / ".ssh/nexus-git-mas/stella").symlink_to(linked / ".ssh/nexus-git-mas/emma")
        cases["the key a link"] = route(home=str(linked))
        # A link in the key's path (the key folder a link elsewhere).
        through = tmpdir(self)
        (through / ".ssh").mkdir()
        (through / ".ssh/known_hosts").write_text("x")
        (through / ".ssh/nexus-git-mas").symlink_to(elsewhere)
        cases["a link in the path"] = route(home=str(through))
        missing = server_home(self, ais=("emma",))
        cases["no key"] = route(home=str(missing))
        loose = server_home(self)
        (loose / ".ssh/nexus-git-mas/stella").chmod(0o644)
        cases["a key others read"] = route(home=str(loose))
        kh_link = server_home(self)
        (kh_link / ".ssh/known_hosts").unlink()
        (kh_link / ".ssh/known_hosts").symlink_to(elsewhere / "stella")
        cases["known_hosts a link"] = route(home=str(kh_link))
        folder = server_home(self)
        (folder / ".ssh/nexus-git-mas/stella").unlink()
        (folder / ".ssh/nexus-git-mas/stella").mkdir()
        cases["the key a folder"] = route(home=str(folder))
        for what, r in cases.items():
            with self.subTest(what):
                self.assertIsNotNone(broker_tools.check_files(r))
        self.assertTrue(key.exists())


class LoginArgv(Hermetic):
    def test_the_argv_takes_nothing_from_any_ssh_config(self):
        r = route(home="/srv/h")
        self.assertEqual(broker_tools.login_argv(r, f"deploy virtualgo.net {COMMIT}"), [
            "/usr/bin/ssh", "-F", "/dev/null", "-T", "-i", "/srv/h/.ssh/nexus-git-mas/stella",
            "-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes", "-oForwardAgent=no",
            "-oForwardX11=no", "-oStrictHostKeyChecking=yes", "-oUpdateHostKeys=no", "-oIdentitiesOnly=yes",
            "-oIdentityAgent=none", "-oPKCS11Provider=none", "-oSecurityKeyProvider=internal",
            "-oKnownHostsCommand=none", "-oCanonicalizeHostname=no",
            "-oSendEnv=-*", "-oProxyCommand=none", "-oProxyJump=none", "-oControlMaster=no", "-oControlPath=none",
            "-oPermitLocalCommand=no", "-oPasswordAuthentication=no", "-oKbdInteractiveAuthentication=no",
            "-oHostbasedAuthentication=no", "-oLogLevel=ERROR", "-oGlobalKnownHostsFile=/dev/null",
            "-oUserKnownHostsFile=/srv/h/.ssh/known_hosts", f"-oHostKeyAlias={WEB}", "-p", "22", "--",
            f"web-deploy@{WEB}", f"deploy virtualgo.net {COMMIT}"])

    def test_real_ssh_settings_ignore_a_hostile_config(self):
        # The one real program here: `ssh -G` prints the settings a connection would use, reading files and
        # connecting nowhere. A config that would swap the key, the user, the address, the known hosts or add a proxy,
        # an agent or sent variables is read when named (the control), and changes nothing of the login's argv, even
        # named before it on the command line (ssh takes the last -F).
        folder = tmpdir(self)
        hostile = folder / "config"
        hostile.write_text("Host *\n  IdentityFile /tmp/evil-key\n  User root\n  Hostname evil.example\n  Port 2222\n"
                           "  ProxyCommand /bin/nc evil.example 22\n  IdentityAgent /tmp/evil-agent\n"
                           "  SendEnv SECRET_TOKEN\n  UserKnownHostsFile /tmp/evil-known\n  HostKeyAlias evil.example\n"
                           "  IdentitiesOnly no\n  PKCS11Provider /tmp/evil.so\n  SecurityKeyProvider /tmp/evil-sk.so\n")

        def shown(argv):
            done = subprocess.run(argv, capture_output=True, text=True, timeout=30, stdin=subprocess.DEVNULL)
            self.assertEqual(done.returncode, 0, done.stderr)
            seen = {}
            for line in done.stdout.splitlines():
                key, _, val = line.partition(" ")
                seen.setdefault(key.lower(), []).append(val)
            return seen

        control = shown(["/usr/bin/ssh", "-G", "-F", str(hostile), "--", f"web-deploy@{WEB}"])
        self.assertIn("/tmp/evil-key", control["identityfile"])
        self.assertEqual(control["proxycommand"], ["/bin/nc evil.example 22"])
        r = route(home=str(folder))
        argv = broker_tools.login_argv(r, "sites")
        self.assertEqual(argv[1:3], ["-F", "/dev/null"])
        # With the key missing ssh falls back to its default keys, the person's own: why check_files refuses a call
        # whose key is not there before ssh runs.
        self.assertNotIn(r["key"], shown(["/usr/bin/ssh", "-G", *argv[1:-1]])["identityfile"])
        self.assertIsNotNone(broker_tools.check_files(r))
        Path(r["key"]).parent.mkdir(parents=True)
        Path(r["key"]).write_text("key")
        Path(r["key"]).chmod(0o600)
        Path(r["known_hosts"]).write_text("")
        self.assertIsNone(broker_tools.check_files(r))
        for each in (["/usr/bin/ssh", "-G", *argv[1:-1]], ["/usr/bin/ssh", "-G", "-F", str(hostile), *argv[1:-1]]):
            with self.subTest(argv=each[:4]):
                seen = shown(each)
                self.assertEqual(seen["identityfile"], [r["key"]])
                self.assertEqual(seen["user"], ["web-deploy"])
                self.assertEqual(seen["hostname"], [WEB])
                self.assertEqual(seen["port"], ["22"])
                self.assertEqual(seen["hostkeyalias"], [WEB])
                self.assertEqual(seen["userknownhostsfile"], [r["known_hosts"]])
                self.assertEqual(seen["globalknownhostsfile"], ["/dev/null"])
                self.assertEqual(seen["identityagent"], ["none"])
                self.assertEqual(seen["identitiesonly"], ["yes"])
                self.assertEqual(seen["securitykeyprovider"], ["internal"])
                self.assertNotIn("proxycommand", seen)
                self.assertNotIn("sendenv", seen)
                self.assertNotIn("evil", json.dumps(seen))

    def test_run_and_copy_never_reach_a_login_by_its_name(self):
        fleet = [("hetzner2", "100.64.0.2")]
        with tempfile.TemporaryDirectory() as home:
            for host in ("web", "virtualgo"):
                with self.assertRaises(ValueError):
                    broker_tools.ssh_argv({"action": "run", "host": host, "command": "sites", "job": "0" * 16}, home,
                                          home, machines=fleet, local=lambda h: False)


class ReachesHere(Hermetic):
    def test_this_machines_names_and_addresses(self):
        class Probe:
            local = ("100.64.0.1",)

            def __init__(self, family, kind):
                pass

            def __enter__(self):
                return self

            def __exit__(self, *exc):
                return False

            def bind(self, address):
                if address[0] not in Probe.local:
                    raise OSError("not here")

        addresses = {"localhost": "127.0.0.1", "box.example": "127.0.0.2", "studio-lan.example": "100.64.0.1",
                     WEB: "100.120.239.14", "v6.example": "::1", "link.example": "169.254.1.1"}

        def resolve(name, *a, **k):
            if name not in addresses:
                raise socket.gaierror("unknown")
            family = socket.AF_INET6 if ":" in addresses[name] else socket.AF_INET
            return [(family, socket.SOCK_STREAM, 6, "", (addresses[name], 22))]

        with mock.patch.object(broker_tools.socket, "gethostname", lambda: "studio.local"), \
                mock.patch.object(broker_tools.socket, "socket", Probe), \
                mock.patch.object(broker_tools.socket, "getaddrinfo", resolve):
            for host in ("localhost", "studio", "studio.local", "studio.tailbd3740.ts.net", "box.example",
                         "studio-lan.example", "v6.example", "link.example", "LOCALHOST."):
                self.assertTrue(broker_tools.reaches_here(host), host)
            for host in (WEB, "unknown.example"):
                self.assertFalse(broker_tools.reaches_here(host), host)


class Places(Hermetic):
    """open_in_places (LOW 7 of the review): walked from the place's descriptor with O_NOFOLLOW, one error for every
    refusal."""

    def test_a_file_is_opened_without_following_any_link_and_refused_alike(self):
        home, tmp, outside = tmpdir(self), tmpdir(self), tmpdir(self)
        (home / "sub").mkdir()
        (home / "sub" / "a.txt").write_text("a")
        (tmp / "t.txt").write_text("t")
        (outside / "secret").write_text("secret")
        (home / "link").symlink_to(outside / "secret")
        (home / "inner").symlink_to(home / "sub" / "a.txt")
        (home / "dirlink").symlink_to(outside, target_is_directory=True)
        (home / ".git").mkdir()
        (home / ".git" / "config").write_text("x")
        os.link(outside / "secret", home / "hard")
        for path, content in (("sub/a.txt", b"a"), (str(home / "sub" / "a.txt"), b"a"), (str(tmp / "t.txt"), b"t")):
            fd = broker_tools.open_in_places(str(home), path, (str(tmp),))
            try:
                self.assertEqual(os.read(fd, 10), content, path)
            finally:
                os.close(fd)
        said = set()
        for path in ("link", "inner", "dirlink/secret", ".git/config", ".GIT/config", "hard", "missing", "sub",
                     "sub/../sub/a.txt", "./sub/a.txt", "../x", str(outside / "secret"), "/etc/passwd", "", None, 7,
                     "sub/a.txt\0x"):
            with self.subTest(path=path):
                with self.assertRaises(ValueError) as caught:
                    broker_tools.open_in_places(str(home), path, (str(tmp),))
                said.add(str(caught.exception).split(" is not a file you can send")[1])
        # One error for every refusal: missing and outside read the same.
        self.assertEqual(len(said), 1, said)


class LoginCall(Hermetic):
    def setUp(self):
        super().setUp()
        self.home = tmpdir(self)
        self.tmp = tmpdir(self)
        self.server = server_home(self)
        self.logins = (route(home=str(self.server)), route(name="virtualgo", user="vg-deploy", host=VG,
                                                           home=str(self.server)),
                       route(ai="emma", home=str(self.server)))
        self.err = io.StringIO()
        patcher = mock.patch("sys.stderr", self.err)
        patcher.start()
        self.addCleanup(patcher.stop)
        # The calls' folders under the stand-in server home, as production's entries set them.
        broker_tools.use_private_root(str(self.server))
        self.addCleanup(setattr, broker_tools, "PRIVATE_ROOT", None)

    def call(self, arguments, fake, ai="stella", logins=None, here=nowhere, **more):
        return asyncio.run(broker_tools.call("nexus_ssh", arguments, ai=ai, home=str(self.home), registry=None,
                                             tmp=(str(self.tmp),), runner=fake.runner,
                                             logins=self.logins if logins is None else logins, here=here, **more))

    def test_a_login_sends_the_one_line_and_waits_for_the_gate(self):
        fake = Fake()
        result = self.call({"action": "login", "host": "web", "login": "web-deploy",
                            "command": f"deploy virtualgo.net {COMMIT}"}, fake)
        self.assertFalse(result["isError"], result)
        self.assertEqual(result["content"][0]["text"], "Exit 0\ndeployed\n")
        [run] = fake.runs
        self.assertEqual(run["argv"], broker_tools.login_argv(self.logins[0], f"deploy virtualgo.net {COMMIT}"))
        self.assertNotIn("nexus-job", " ".join(run["argv"]))
        # No deadline of nexus's own: a login runs until the gate answers (Glenn, 2026-12-16: no time limit for a deploy).
        self.assertIsNone(broker_tools.LOGIN_SECONDS)
        self.assertIsNone(run["timeout"])
        self.assertEqual(run["stdin"], b"")
        # The call's folder is the server login's own, never the AI's home or tmp.
        cwd = Path(run["cwd"])
        self.assertTrue(cwd.is_relative_to(self.server / ".nexus/server/broker-tmp"))
        self.assertEqual(stat.S_IMODE(os.stat(self.server / ".nexus/server/broker-tmp").st_mode), 0o700)
        log = self.err.getvalue()
        self.assertIn("ai=stella tool=nexus_ssh target=web-deploy@web command=login result=exit 0", log)
        self.assertNotIn(COMMIT, log)
        fake = Fake(answer=(1, b"refused: unknown verb\n", False))
        result = self.call({"action": "login", "host": "web", "login": "web-deploy", "command": "sh"}, fake)
        self.assertTrue(result["isError"])
        self.assertEqual(result["content"][0]["text"], "Exit 1\nrefused: unknown verb\n")

    def test_stdin_is_the_checked_file_even_if_its_path_is_swapped_for_a_link(self):
        # HIGH 1 of the review: the AI swaps the path for a link to a key between the check and the read. The command's
        # standard input is the descriptor that was checked, so the key never goes out.
        (self.home / "release.tar").write_bytes(b"archive")
        secret = self.server / ".ssh" / "nexus-git-mas" / "emma"
        opened = broker_tools.open_in_places

        def swap_after_open(home, path, tmp=()):
            fd = opened(home, path, tmp)
            (self.home / "release.tar").unlink()
            (self.home / "release.tar").symlink_to(secret)
            return fd

        def swap_again(argv, cwd):
            (self.home / "release.tar").unlink()
            (self.home / "release.tar").symlink_to(Path.home() / ".ssh" / "id_ed25519")

        fake = Fake(during=swap_again)
        with mock.patch.object(broker_tools, "open_in_places", swap_after_open):
            result = self.call({"action": "login", "host": "virtualgo", "login": "vg-deploy", "command": "deploy v1",
                                "path": "release.tar", "timeoutSeconds": 1200}, fake)
        self.assertFalse(result["isError"], result)
        self.assertEqual(fake.runs[0]["stdin"], b"archive")
        self.assertEqual(fake.runs[0]["timeout"], 1200)
        # And a path that is a link when the call is made is refused, never followed.
        fake = Fake()
        result = self.call({"action": "login", "host": "virtualgo", "login": "vg-deploy", "command": "deploy v1",
                            "path": "release.tar"}, fake)
        self.assertTrue(result["isError"])
        self.assertEqual(fake.runs, [])

    def test_a_copy_to_sends_a_copy_no_ai_can_reach(self):
        # HIGH 1, copy_to: the copy scp sends is in the call's own folder, under the server login's, never in the AI's
        # home or tmp; swapping the AI's path after the copy changes nothing sent.
        (self.tmp / "out.txt").write_text("mine")
        seen = []

        async def ssh(arguments, home, cwd, registry, tmp=()):
            return broker_tools.ssh_argv(arguments, home, cwd, machines=[("h", "")], local=lambda host: False,
                                         tmp=tmp)

        async def runner(argv, cwd, timeout=None):
            (self.tmp / "out.txt").unlink()
            (self.tmp / "out.txt").symlink_to(self.server / ".ssh" / "nexus-git-mas" / "emma")
            sent = Path(argv[-2])
            seen.append((sent, sent.read_text(), cwd))
            return 0, b"", False

        result = asyncio.run(broker_tools.call("nexus_ssh", {"action": "copy_to", "host": "h",
                                                             "path": str(self.tmp / "out.txt"), "remote": "/r/o"},
                                               ai="stella", home=str(self.home), tmp=(str(self.tmp),),
                                               runner=runner, ssh=ssh))
        self.assertFalse(result["isError"], result)
        [(sent, text, cwd)] = seen
        self.assertEqual(text, "mine")
        root = self.server / ".nexus/server/broker-tmp"
        self.assertTrue(sent.is_relative_to(root) and Path(cwd).is_relative_to(root))
        for place in (self.home, self.tmp):
            self.assertFalse(sent.is_relative_to(place))

    def test_the_calls_folder_is_refused_where_an_ai_writes(self):
        fake = Fake()
        call = {"action": "login", "host": "web", "login": "web-deploy", "command": "sites"}
        # Under the AI's tmp (the Claude driver's TMPDIR was the hole).
        broker_tools.PRIVATE_ROOT = self.tmp / "broker"
        result = self.call(call, fake)
        self.assertTrue(result["isError"])
        self.assertIn("where the AI writes", result["content"][0]["text"])
        # A link, or open to others.
        target = tmpdir(self)
        os.symlink(target, self.server / "linked")
        broker_tools.PRIVATE_ROOT = self.server / "linked"
        self.assertTrue(self.call(call, fake)["isError"])
        loose = self.server / "loose"
        loose.mkdir(mode=0o755)
        loose.chmod(0o755)
        broker_tools.PRIVATE_ROOT = loose
        self.assertTrue(self.call(call, fake)["isError"])
        # An AI whose home is the server login's own home still gets its folder under ~/.nexus, which every wall keeps
        # it out of.
        with mock.patch.object(broker_tools, "server_home", lambda: str(self.server)):
            broker_tools.use_private_root()
            fake = Fake()
            result = asyncio.run(broker_tools.call("nexus_ssh", call, ai="stella", home=str(self.server),
                                                   runner=fake.runner, logins=self.logins, here=nowhere))
        self.assertFalse(result["isError"], result)
        self.assertTrue(Path(fake.runs[0]["cwd"]).is_relative_to(self.server / ".nexus/server/broker-tmp"))
        # A walled copy (run and copies) is refused the same way.
        broker_tools.PRIVATE_ROOT = self.home / "broker"
        fake = Fake()
        result = asyncio.run(broker_tools.call("nexus_ssh", {"action": "run", "host": "h", "command": "true"},
                                               ai="stella", home=str(self.home), runner=fake.runner))
        self.assertTrue(result["isError"])
        self.assertEqual(fake.runs, [])

    def test_every_refusal_runs_no_ssh(self):
        call = {"action": "login", "host": "web", "login": "web-deploy", "command": "sites"}
        no_key = server_home(self, ais=("emma",))
        cases = {
            "another AI's route": (call, "aurora", None, nowhere, "No deploy login"),
            "Emma asking for Stella's virtualgo login": ({**call, "host": "virtualgo", "login": "vg-deploy"}, "emma",
                                                         None, nowhere, "No deploy login"),
            "an unlisted host": ({**call, "host": "mail"}, "stella", None, nowhere, "No deploy login"),
            "a disabled entry (the launcher gave no route)": ({**call, "host": "virtualgo", "login": "vg-deploy"},
                                                             "stella", self.logins[:1], nowhere, "No deploy login"),
            "no routes at all": (call, "stella", (), nowhere, "Yours: none"),
            "root": ({**call, "login": "root"}, "stella", None, nowhere, "No deploy login"),
            "nova": ({**call, "login": "nova"}, "stella", None, nowhere, "No deploy login"),
            "the person's login": ({**call, "login": "glenn"}, "stella", None, nowhere, "No deploy login"),
            "a newline": ({**call, "command": "sites\nsh"}, "stella", None, nowhere, "one space apart"),
            "non-ASCII": ({**call, "command": "sités"}, "stella", None, nowhere, "one space apart"),
            "an option word": ({**call, "command": "deploy -x"}, "stella", None, nowhere, "one space apart"),
            "over-long": ({**call, "command": "a" * 1025}, "stella", None, nowhere, "at most 1024"),
            "no key of its own": (call, "stella", (route(home=str(no_key)),), nowhere, "not set up for you"),
            "a host that is this machine": (call, "stella", None, lambda host: True, "on this machine"),
            "a job field": ({**call, "job": "0" * 16}, "stella", None, nowhere, "not job"),
            "a bad timeout": ({**call, "timeoutSeconds": "9"}, "stella", None, nowhere, "timeoutSeconds"),
            "stdin from outside": ({**call, "path": "/etc/passwd"}, "stella", None, nowhere, "not a file you can send"),
        }
        for what, (arguments, ai, logins, here, why) in cases.items():
            with self.subTest(what):
                fake = Fake()
                result = self.call(arguments, fake, ai=ai, logins=logins, here=here)
                self.assertTrue(result["isError"], result)
                self.assertIn(why, result["content"][0]["text"])
                self.assertEqual(fake.runs, [])
        self.assertIn("command=login result=refused", self.err.getvalue())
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

        logins = [route(), route(ai="emma")]
        request = {"name": "nexus_ssh", "arguments": {"action": "login"}, "ai": "emma", "home": str(self.home),
                   "registry": None, "logins": [value(r) for r in logins]}
        out = io.StringIO()
        with mock.patch.object(broker_tools, "server_login", lambda: "person"):
            broker_tools.mcp_call(io.BytesIO(json.dumps(request).encode()), out, call_tool=call_tool)
            self.assertEqual(seen["logins"], (route(ai="emma"),))
            for bad in ("not a list", [7], ["{"], [value(route(user="person"))],
                        [value({**route(ai="emma"), "key": broker_tools.login_files("stella")[0]})]):
                out = io.StringIO()
                broker_tools.mcp_call(io.BytesIO(json.dumps({**request, "logins": bad}).encode()), out,
                                      call_tool=call_tool)
                self.assertTrue(json.loads(out.getvalue())["isError"], bad)

    def test_every_production_entry_makes_its_folders_the_servers_own(self):
        # Read from the syntax, not the text: the rpc driver's main and broker_tools' mcp-call entry each call
        # use_private_root() before anything else runs a call.
        from nexus_rpc import driver

        def calls(body):
            return [node.func for statement in body for node in ast.walk(statement) if isinstance(node, ast.Call)]

        def names(funcs):
            return [f.attr if isinstance(f, ast.Attribute) else getattr(f, "id", None) for f in funcs]

        main = next(n for n in ast.parse(Path(driver.__file__).read_text()).body
                    if isinstance(n, ast.FunctionDef) and n.name == "main")
        self.assertIn("use_private_root", names(calls(main.body[:4])))
        entry = next(n for n in ast.parse(Path(broker_tools.__file__).read_text()).body
                     if isinstance(n, ast.If) and "__main__" in ast.unparse(n.test))
        order = names(calls(entry.body))
        self.assertIn("use_private_root", order)
        self.assertLess(order.index("use_private_root"), order.index("mcp_call"))
        broker_tools.use_private_root()
        self.assertEqual(broker_tools.PRIVATE_ROOT,
                         Path(broker_tools.server_home()) / ".nexus" / "server" / "broker-tmp")

    def login_with(self, name, content=None, fake=None, **more):
        if content is not None:
            (self.home / name).write_bytes(content)
        fake = fake or Fake()
        result = self.call({"action": "login", "host": "virtualgo", "login": "vg-deploy", "command": "deploy v1",
                            "path": name, **more}, fake)
        return result, fake

    def test_a_fifo_is_never_stdin_and_never_blocks(self):
        os.mkfifo(self.home / "pipe")
        result, fake = self.login_with("pipe")
        self.assertTrue(result["isError"])
        self.assertIn("is not a file you can send", result["content"][0]["text"])
        self.assertEqual(fake.runs, [])

    def test_stdin_over_the_limit_is_refused_unread_sparse_or_not(self):
        big = self.home / "big"
        with open(big, "wb") as f:
            f.truncate(broker_tools.LOGIN_STDIN_MOST + 1)       # sparse: no data blocks, nothing read
        result, fake = self.login_with("big")
        self.assertTrue(result["isError"])
        self.assertIn("over 512 MiB", result["content"][0]["text"])
        self.assertEqual(fake.runs, [])
        # At the limit reads; one byte past it does not (a smaller limit, so nothing large is sent).
        with mock.patch.object(broker_tools, "LOGIN_STDIN_MOST", 8):
            result, fake = self.login_with("eight", b"12345678")
            self.assertFalse(result["isError"], result)
            self.assertEqual(fake.runs[0]["stdin"], b"12345678")
            result, fake = self.login_with("nine", b"123456789")
            self.assertTrue(result["isError"])
            self.assertEqual(fake.runs, [])

    def test_stdin_is_what_was_checked_even_if_the_file_grows(self):
        def grow(argv, cwd):
            with open(self.home / "grows", "ab") as f:
                f.write(b" and then a key")
        result, fake = self.login_with("grows", b"release", fake=Fake(during=grow))
        self.assertFalse(result["isError"], result)
        self.assertEqual(fake.runs[0]["stdin"], b"release")

    def test_a_command_that_reads_no_stdin_ends_the_copy(self):
        class Unread(Fake):
            async def runner(self, argv, cwd, timeout=None, stdin=None):
                self.runs.append({"argv": argv})
                return self.answer
        # Far more than a pipe holds: the copy stops when ssh is gone, and the call returns.
        result, fake = self.login_with("large", b"x" * (4 * 1024 * 1024), fake=Unread())
        self.assertFalse(result["isError"], result)
        self.assertEqual(len(fake.runs), 1)

    def test_a_wall_directory_holding_the_root_and_the_ais_own_nexus_are_refused(self):
        call = {"action": "login", "host": "web", "login": "web-deploy", "command": "sites"}
        with mock.patch.object(broker_tools, "server_home", lambda: str(self.server)):
            broker_tools.use_private_root()
            # A directory the AI's wall writes that is the root or holds it (a memory dir, writable_dirs).
            for written in (self.server, self.server / ".nexus", self.server / ".nexus/server/broker-tmp"):
                with self.subTest(written=str(written)), \
                        mock.patch.dict(os.environ, {"NEXUS_WALL_WRITE": str(written)}):
                    fake = Fake()
                    result = self.call(call, fake)
                    self.assertTrue(result["isError"], result)
                    self.assertIn("where the AI writes", result["content"][0]["text"])
                    self.assertEqual(fake.runs, [])
            # A wall directory beside it (a memory dir under ~/.nexus/server/ais) is not the root's.
            beside = self.server / ".nexus/server/ais/stella/memory"
            beside.mkdir(parents=True)
            with mock.patch.dict(os.environ, {"NEXUS_WALL_WRITE": str(beside)}):
                fake = Fake()
                self.assertFalse(self.call(call, fake)["isError"])
            # An AI whose own place is ~/.nexus itself, or inside it, gets no exemption.
            for place in (self.server / ".nexus", self.server / ".nexus/server"):
                with self.subTest(place=str(place)):
                    fake = Fake()
                    result = asyncio.run(broker_tools.call("nexus_ssh", call, ai="stella", home=str(place),
                                                           runner=fake.runner, logins=self.logins, here=nowhere))
                    self.assertTrue(result["isError"], result)
                    self.assertEqual(fake.runs, [])


if __name__ == "__main__":
    unittest.main()
