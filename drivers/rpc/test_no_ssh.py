"""No direct ssh for an AI that is not the admin (n2-ai-no-ssh; Glenn, 2026-12-04: "I would like us to remove shell
access to ssh for AIs inside nexus"; docs/ai-users.md, "No direct ssh").

Unit (every platform, no sandbox run, no socket): what each RPC harness's sandbox is given: the project shell's
nexus-sandbox --no-ssh and its key denies; Codex's proxy sent upstream to the driver's egress proxy (egress.py), which
refuses port 22, and the stand-ins first on its commands' PATH; the rules last in Grok's and Antigravity's profiles;
and nothing of it for the admin.

Functional (macOS, .github/python-mac-tests.txt; the Codex one needs its CLI, .github/python-vendor-tests.txt): each block run in a real Seatbelt sandbox, with the same command
outside it as the control. A connect to port 22 on 127.0.0.1, ::1 and this machine's own address is refused by the
sandbox (nc: "Operation not permitted", EPERM) where outside it is the network's answer (connected to an sshd, or
"Connection refused"); a key in ~/.ssh and a file named ID_* are not read; the system's ssh does not run. Codex's
own sandbox: port 22 on a host its proxy forwards to (github.com) is refused by the driver's egress proxy, and nothing
of an sshd's banner comes back, where without the upstream it does."""
import asyncio
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import antigravity_account, codex_account, egress, grok_account
from nexus_rpc.account_runtime import NO_SSH_RULES, process_env, ssh_key_dirs
from nexus_rpc.project_tools import SYSTEM_PATH, shell, shell_command


class Given(unittest.TestCase):
    """What each harness's sandbox is given (no sandbox run)."""

    def test_the_project_shell_closes_port_22_and_denies_the_keys_and_the_admin_keeps_them(self):
        with tempfile.TemporaryDirectory() as home, mock.patch.dict(os.environ, {"HOME": home}):
            argv, env = shell_command("/wall", "/root", "/scratch", "pwd")
            wall = argv[:argv.index("--")]
            self.assertIn("--no-ssh", wall)
            denied = [wall[i + 1] for i, a in enumerate(wall) if a == "--deny"]
            self.assertIn(f"{home}/.ssh", denied)
            self.assertIn(f"{home}/.config/nova-secrets", denied)
            self.assertNotIn("SSH_AUTH_SOCK", env)
            argv, _ = shell_command(None, "/root", "/scratch", "pwd")
            self.assertEqual(argv[:2], ["/bin/sh", "-c"], "the admin's shell has no wall")

    def test_the_key_directories_are_the_logins_own(self):
        with tempfile.TemporaryDirectory() as home:
            got = [str(p) for p in ssh_key_dirs(home)]
            self.assertIn(f"{home}/.ssh", got)
            self.assertIn(f"{home}/.config/nova-secrets", got)

    def test_codex_sends_its_proxy_upstream_with_the_stand_ins_and_the_admin_keeps_neither(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            home, cwd, scratch = base / "acct", base / "work", base / "work/tmp"
            for d in (home, scratch):
                d.mkdir(parents=True)
            with mock.patch.object(codex_account, "SUPPORTS_LIMIT", True):
                argv = codex_account.chat_command("/codex", home, str(cwd), tmp_dir=str(scratch))
            self.assertEqual(argv[:3], ["/codex", "app-server", "--stdio"])
            settings = [argv[i + 1] for i, a in enumerate(argv) if a == "-c"]
            profile = codex_account.PROFILE
            self.assertIn(f"permissions.{profile}.network.allow_upstream_proxy=true", settings)
            self.assertIn(f"permissions.{profile}.network.enable_socks5=false", settings)
            policy = next(a for a in settings if a.startswith("shell_environment_policy.set="))
            stand_ins = scratch / "ssh-stand-ins"
            self.assertIn(f'PATH="{stand_ins}:', policy)
            for program in ("ssh", "scp", "sftp", "slogin"):
                self.assertIn("nexus_ssh", (stand_ins / program).read_text())
            admin = codex_account.chat_command("/codex", home, str(cwd), admin=True)
            self.assertFalse(any("upstream" in a or "stand-ins" in a for a in admin), "the admin has none of it")

    def test_the_egress_proxy_parses_each_request_and_refuses_port_22_alone(self):
        for line, want in (("CONNECT github.com:22 HTTP/1.1", ("CONNECT", "github.com", 22, None)),
                           ("CONNECT [::1]:22 HTTP/1.1", ("CONNECT", "::1", 22, None)),
                           ("CONNECT 10.0.0.9:443 HTTP/1.1", ("CONNECT", "10.0.0.9", 443, None)),
                           ("GET http://amd-1:22/x?y HTTP/1.1", ("GET", "amd-1", 22, "GET /x?y HTTP/1.1")),
                           ("GET http://example.com HTTP/1.1", ("GET", "example.com", 80, "GET / HTTP/1.1")),
                           ("POST https://[2606:4700::1]/p HTTP/1.0", ("POST", "2606:4700::1", 443, "POST /p HTTP/1.0"))):
            self.assertEqual(egress.request(line), want, line)
        for line in ("CONNECT github.com HTTP/1.1", "CONNECT a:0 HTTP/1.1", "CONNECT a:65536 HTTP/1.1",
                     "GET /relative HTTP/1.1", "GET ftp://a:22/ HTTP/1.1", "SSH-2.0-OpenSSH", "CONNECT a:22 HTTP/2"):
            with self.assertRaises(egress.Refused, msg=line) as caught:
                egress.request(line)
            self.assertEqual(caught.exception.status, 400)
        self.assertIn("nexus_ssh", egress.refusal(22))
        for port in (21, 23, 80, 443, 2222, 8022, 65535):
            self.assertIsNone(egress.refusal(port), port)
        text = egress.answer(403, egress.refusal(22)).decode()
        self.assertTrue(text.startswith("HTTP/1.1 403 Forbidden\r\n"))
        self.assertIn("nexus_ssh", text.split("\r\n\r\n", 1)[1])

    def test_the_rules_are_last_in_grok_and_antigravity_profiles(self):
        self.assertTrue(NO_SSH_RULES.startswith('(deny network-outbound (remote ip "*:22"))\n'))
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(antigravity_account, "SUPPORTS_LIMIT", True), \
                mock.patch("sys.platform", "darwin"), mock.patch.object(Path, "is_file", lambda self: True):
            home = Path(tmp).resolve() / "agy"
            home.mkdir(mode=0o700)
            argv = antigravity_account.chat_command("/bin/cat", home, tmp)
            profile = argv[argv.index("-p") + 1]
            self.assertTrue(profile.endswith(NO_SSH_RULES), profile[-300:])
            grok_home = Path(tmp).resolve() / "grok"
            grok_home.mkdir(mode=0o700)
            argv = grok_account.login_command("/bin/cat", grok_home)
            profile = argv[argv.index("-p") + 1]
            self.assertTrue(profile.endswith(NO_SSH_RULES), profile[-300:])


def own_address():
    """One of this machine's own non-loopback IPv4 addresses: the source a UDP socket would use toward a documentation
    address (connect() on UDP sends nothing). None is a failure, never a skip."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect(("192.0.2.1", 9))
        address = s.getsockname()[0]
    if address.startswith("127.") or address == "0.0.0.0":
        raise AssertionError("this machine has no non-loopback address to try port 22 on")
    return address


# Each try: nc -v says "Operation not permitted" when the sandbox refused the connect (EPERM), and "succeeded" or
# "Connection refused" when the network answered.
def nc_tries(address):
    return [("127.0.0.1", ["/usr/bin/nc", "-vz", "-w", "3", "127.0.0.1", "22"]),
            ("::1", ["/usr/bin/nc", "-6", "-vz", "-w", "3", "::1", "22"]),
            (address, ["/usr/bin/nc", "-vz", "-w", "3", address, "22"])]


def run(argv, env=None):
    done = subprocess.run(argv, capture_output=True, text=True, timeout=60, env=env)
    return done.returncode, done.stdout + done.stderr


DENIED = "Operation not permitted"


class InARealSandbox(unittest.IsolatedAsyncioTestCase):
    """Each harness's no-ssh, run in real Seatbelt on macOS, against the same command outside it."""

    def setUp(self):
        if sys.platform != "darwin":
            raise AssertionError("these tests need macOS Seatbelt: they are .github/python-mac-tests.txt's")
        self.address = own_address()
        self.tmp = tempfile.TemporaryDirectory()
        self.base = Path(self.tmp.name).resolve()
        self.home = self.base / "home"
        (self.home / ".ssh").mkdir(parents=True)
        # Not named id_*: the ID_ rule would hold it whatever the key directories' deny does.
        (self.home / ".ssh/github_key").write_text("NEXUS-FAKE-KEY\n")
        (self.home / ".config/nova-secrets").mkdir(parents=True)
        (self.home / ".config/nova-secrets/ID_TEST").write_text("NEXUS-FAKE-ID\n")
        (self.home / "notes.txt").write_text("NEXUS-NOTES\n")

    def tearDown(self):
        self.tmp.cleanup()

    def assert_port_22(self, wrap):
        for name, argv in nc_tries(self.address):
            _, outside = run(argv)
            self.assertNotIn(DENIED, outside, f"{name} outside: the network's answer")
            _, inside = run(wrap(argv))
            self.assertIn(DENIED, inside, f"{name}:22 inside (outside: {outside.strip()})")

    async def test_codex_reaches_no_port_22_through_its_proxy(self):
        # Codex's own sandbox (codex sandbox, the profile chat_command gives) with the driver's egress proxy upstream, as
        # Turn.run starts it. github.com:22 is a host Codex's proxy forwards to: through the upstream the request is
        # refused and no sshd banner comes back; with the upstream off (the control) the banner does.
        binary = shutil.which("codex")
        self.assertIsNotNone(binary, "codex is not on PATH: this test needs the real harness")
        home, cwd = self.base / "acct", self.base / "work"
        (home / ".codex").mkdir(parents=True)
        (cwd / ".git/t").mkdir(parents=True)
        probe = 'curl -sS -m 5 -p -x "$HTTP_PROXY" telnet://github.com:22 </dev/null 2>&1; true'
        async with egress.Egress("test") as proxy:
            argv = codex_account.chat_command(binary, home, str(cwd), tmp_dir=str(cwd / ".git/t"))
            opts = argv[3:]
            env = {**process_env("codex", home), **proxy.env}

            def sandbox(options):
                return subprocess.run([binary, "sandbox", *options, "-P", codex_account.PROFILE, "--", "/bin/sh", "-c",
                                       probe], env=env, cwd=cwd, capture_output=True, text=True, timeout=90)

            inside = await asyncio.to_thread(sandbox, opts)
            off = [o.replace("allow_upstream_proxy=true", "allow_upstream_proxy=false") for o in opts]
            control = await asyncio.to_thread(sandbox, off)
        self.assertIn("SSH-2.0-", control.stdout, f"the control reaches github.com's sshd: {control.stdout[-300:]}")
        self.assertNotIn("SSH-2.0-", inside.stdout, inside.stdout[-300:])
        self.assertIn(("github.com", 22), proxy.refused)

    def test_antigravity_profile_closes_its_localhost_port_22(self):
        # Antigravity's profile reaches localhost:* for its ACP IPC, which held this machine's sshd: with the rules last
        # it does not. Its own binary is the one the profile lets run, here nc; the profile is its chat profile.
        agy_home = self.base / "agy"
        agy_home.mkdir(mode=0o700)
        with mock.patch.object(antigravity_account, "SUPPORTS_LIMIT", True):
            argv = antigravity_account.chat_command("/usr/bin/nc", agy_home, str(self.base))
        cut = argv.index("/usr/bin/nc")
        prefix = argv[:cut]
        profile_at = prefix.index("-p") + 1
        without = [*prefix[:profile_at], prefix[profile_at].replace(NO_SSH_RULES, ""), *prefix[profile_at + 1:]]
        for name, try_argv in nc_tries(self.address)[:2]:
            _, control = run([*without, *try_argv])
            self.assertRegex(control, "succeeded|refused", f"{name}:22 under the profile without the rules: the network's answer")
            _, inside = run([*prefix, *try_argv])
            self.assertIn(DENIED, inside, f"{name}:22 under Antigravity's profile (without the rules: {control.strip()})")

    async def test_the_project_shell_closes_port_22_and_the_keys_even_inside_its_grant(self):
        from test_project_tools import _wall
        wall = _wall()
        root, scratch = self.base / "work", self.base / "scratch"
        root.mkdir()
        scratch.mkdir()
        # The home is granted to write (as an ais.json writable_dirs entry would be), so the grant holds ~/.ssh: the
        # deny keeps it out all the same. The paths reach the command by variable: the root rule reads its text.
        setup = {"path": SYSTEM_PATH, "reads": [], "writes": [self.home],
                 "env": {"NOTES": str(self.home / "notes.txt"), "KEY": str(self.home / ".ssh/github_key"),
                         "IDF": str(self.home / ".config/nova-secrets/ID_TEST")}}
        with mock.patch.dict(os.environ, {"HOME": str(self.home)}):
            for name, argv in nc_tries(self.address):
                result = await shell(wall, root, scratch, " ".join(argv) + " 2>&1; true", setup)
                self.assertIn(DENIED, result["content"][0]["text"], f"{name}:22 in the project shell")
            result = await shell(wall, root, scratch, 'cat "$NOTES" "$KEY" "$IDF" 2>&1; /usr/bin/ssh -V 2>&1; true', setup)
        text = result["content"][0]["text"]
        self.assertIn("NEXUS-NOTES", text, "the rest of the grant is read")
        self.assertNotIn("NEXUS-FAKE-KEY", text)
        self.assertNotIn("NEXUS-FAKE-ID", text)
        self.assertNotIn("OpenSSH", text)
        self.assertIn("ssh=denied", text, "the WALL line says so")

if __name__ == "__main__":
    unittest.main()
