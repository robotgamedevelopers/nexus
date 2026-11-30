"""The Codex permission profile an AI's commands run under, and the GitHub grant its git reaches through the driver."""
import asyncio
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import codex_account
from nexus_rpc import broker_tools
from nexus_rpc.git_grant import GitGrant, git_env, parse_alias, parse_repository, ssh_argv


class FakeGrant:
    directory = Path("/private/tmp/nexus-git-x")
    sockets = (Path("/private/tmp/nexus-git-x/git-upload-pack"), Path("/private/tmp/nexus-git-x/git-receive-pack"))
    env = {"GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": "protocol.ext.allow", "GIT_CONFIG_VALUE_0": "user"}


def setting(command, prefix):
    values = [command[i + 1] for i, item in enumerate(command) if item == "-c" and command[i + 1].startswith(prefix)]
    return values[-1] if values else None


class Profile(unittest.TestCase):
    def setUp(self):
        root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, root)
        self.operator = root / "operator"
        self.home = self.operator / ".nexus/server/harness/codex/one"
        self.home.mkdir(parents=True)
        self.cwd = root / "home"
        (self.cwd / ".git/hooks").mkdir(parents=True)
        (self.cwd / ".git/config").write_text("")
        self.tmp = root / "tmp"
        self.tmp.mkdir()
        for patch in (mock.patch.dict(os.environ, {"HOME": str(self.operator)}),
                      mock.patch.object(codex_account, "SUPPORTS_LIMIT", True)):
            patch.start()
            self.addCleanup(patch.stop)

    def command(self, **options):
        return codex_account.chat_command("codex", self.home, str(self.cwd), tmp_dir=str(self.tmp), **options)

    def filesystem(self, command):
        value = setting(command, f"permissions.{codex_account.PROFILE}.filesystem=")
        return dict(item.split("=") for item in value.split("=", 1)[1].strip("{}").split(", "))

    def test_the_ai_commits_in_its_own_home_and_its_hooks_stay_read_only(self):
        for limited in (False, True):
            access = self.filesystem(self.command(limited=limited))
            git = self.cwd.resolve() / ".git"
            self.assertEqual(access[json.dumps(str(git))], '"write"')
            self.assertEqual(access[json.dumps(str(git / "hooks"))], '"read"')
            self.assertEqual(access[json.dumps(str(git / "config"))], '"read"')

    def test_the_ai_has_its_own_writable_tmpdir(self):
        command = self.command()
        self.assertEqual(self.filesystem(command)[json.dumps(str(self.tmp.resolve()))], '"write"')
        with mock.patch.object(codex_account, "user_temp_dir", return_value=self.tmp.parent.resolve() / "user"):
            self.assertEqual(self.filesystem(self.command())[json.dumps(str(self.tmp.parent.resolve() / "user"))], '"write"')
        self.assertNotIn('":slash_tmp"', self.filesystem(command))
        self.assertIn(f"TMPPREFIX={json.dumps(str(self.tmp.resolve() / 'zsh'))}", setting(command, "shell_environment_policy.set="))
        self.assertIn(f"TMPDIR={json.dumps(str(self.tmp.resolve()))}", setting(command, "shell_environment_policy.set="))

    def test_network_through_the_proxy_reaches_only_the_granted_sockets(self):
        profile = f"permissions.{codex_account.PROFILE}.network"
        for grant, sockets in ((None, "{}"), (FakeGrant(), "{" + ", ".join(
                f'{json.dumps(str(path))}="allow"' for path in FakeGrant.sockets) + "}")):
            command = self.command(git_grant=grant)
            self.assertEqual(setting(command, profile + ".enabled="), profile + ".enabled=true")
            self.assertEqual(setting(command, "features.network_proxy="), "features.network_proxy=true")
            self.assertEqual(setting(command, profile + ".unix_sockets="), profile + ".unix_sockets=" + sockets)
        self.assertIn('GIT_CONFIG_KEY_0="protocol.ext.allow"', setting(command, "shell_environment_policy.set="))

    def test_a_limited_ai_runs_git_without_the_persons_gitconfig(self):
        self.assertNotIn("GIT_CONFIG_GLOBAL", setting(self.command(), "shell_environment_policy.set="))
        self.assertIn('GIT_CONFIG_GLOBAL="/dev/null"', setting(self.command(limited=True), "shell_environment_policy.set="))


class Grant(unittest.TestCase):
    def test_any_github_repository_over_the_persons_login_or_the_ais_alias(self):
        self.assertEqual(parse_alias("github.com"), "github.com")
        self.assertEqual(parse_repository("mas-bandwidth/stella.git"), "mas-bandwidth/stella")
        self.assertEqual(parse_repository("robotgamedevelopers/inky"), "robotgamedevelopers/inky")
        for bad in ("a/../b", "a/b c", "-x/y", "a", "", "a/b/c"):
            with self.assertRaises(ValueError, msg=bad):
                parse_repository(bad)
        for bad in ("-oProxyCommand=x", "a..b", "", "A b"):
            with self.assertRaises(ValueError, msg=bad):
                parse_alias(bad)

    def test_ssh_reaches_only_github_and_only_gits_two_services(self):
        argv = ssh_argv("github.com", "mas-bandwidth/stella", "git-receive-pack")
        self.assertIn("-oHostname=github.com", argv)
        self.assertIn("-oForwardAgent=no", argv)
        self.assertEqual(argv[-2:], ["git@github.com", "git-receive-pack 'mas-bandwidth/stella.git'"])
        with self.assertRaises(ValueError):
            ssh_argv("github.com", "mas-bandwidth/stella", "sh")

    def test_every_github_url_goes_to_the_grant(self):
        env = git_env(Path("/private/tmp/nexus-git-x"))
        pairs = {(env[f"GIT_CONFIG_KEY_{i}"], env[f"GIT_CONFIG_VALUE_{i}"]) for i in range(int(env["GIT_CONFIG_COUNT"]))}
        base = "url.ext::/bin/sh /private/tmp/nexus-git-x/git-connect /private/tmp/nexus-git-x %S .insteadOf"
        self.assertIn(("protocol.ext.allow", "user"), pairs)
        for url in ("git@github.com:", "https://github.com/", "ssh://git@github.com/"):
            self.assertIn((base, url), pairs)


class Broker(unittest.TestCase):
    """nexus_github and nexus_ssh: what they run, and what they refuse, with no process started."""

    def test_a_native_bus_ai_is_named_in_the_log(self):
        # Johnny (Grok) and Aurora (Muse) have no --bus-sender; their calls were logged ai=- on Studio, 2026-11-29.
        from types import SimpleNamespace
        from nexus_rpc.driver import ai_name
        self.assertEqual(ai_name(SimpleNamespace(bus_sender="stella@studio", tool_principal="x")), "stella")
        self.assertEqual(ai_name(SimpleNamespace(bus_sender=None, tool_principal="johnny")), "johnny")
        self.assertEqual(ai_name(SimpleNamespace()), "")

    def test_gh_runs_on_the_persons_login_but_never_reaches_a_credential(self):
        self.assertEqual(broker_tools.gh_argv(["pr", "create", "--repo", "o/r", "--title", "t", "--body", "a@b"],
                                              gh="/gh")[1:], ["pr", "create", "--repo", "o/r", "--title", "t", "--body", "a@b"])
        for bad in (["auth", "token"], ["auth", "status", "--show-token"], ["config", "get", "oauth_token"],
                    ["secret", "list"], ["repo", "clone", "o/r"], ["pr", "checkout", "1"],
                    ["api", "user", "-F", "x=@/Users/glenn/.ssh/id_ed25519"], ["api", "--input", "/etc/passwd", "x"],
                    ["pr", "create", "--body-file", "/Users/glenn/.config/gh/hosts.yml"],
                    ["api", "--hostname", "evil.example", "user"], ["extension", "install", "x"], []):
            with self.assertRaises(ValueError, msg=bad):
                broker_tools.gh_argv(bad, gh="/gh")

    def test_ssh_runs_on_a_named_machine_and_copies_only_within_the_home(self):
        root = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, root)
        cwd = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, cwd)
        (root / ".git" / "hooks").mkdir(parents=True)
        (root / "out.txt").write_text("x")
        (root / "sub").mkdir()
        argv, finish = broker_tools.ssh_argv({"action": "run", "host": "hetzner2", "command": "uptime"}, root, cwd)
        self.assertEqual(argv[0], "/usr/bin/ssh")
        self.assertEqual(argv[-3:], ["--", "hetzner2", "uptime"])
        self.assertIsNone(finish)
        argv, _ = broker_tools.ssh_argv({"action": "copy_to", "host": "mini-m5", "path": "out.txt", "remote": "/tmp/o"},
                                        root, cwd)
        self.assertEqual(argv[-1], "mini-m5:/tmp/o")
        self.assertEqual((Path(argv[-2]).name, Path(argv[-2]).read_text()), ("out.txt", "x"))
        self.assertTrue(Path(argv[-2]).is_relative_to(cwd))
        (root / "link").symlink_to("/etc/hosts")
        (root / "inside").symlink_to(root / "out.txt")
        argv, _ = broker_tools.ssh_argv({"action": "copy_to", "host": "h", "path": "inside", "remote": "/tmp"}, root, cwd)
        self.assertEqual(Path(argv[-2]).read_text(), "x")
        for bad in ({"action": "run", "host": "-oProxyCommand=sh", "command": "x"},
                    {"action": "copy_to", "host": "h", "path": "../escape", "remote": "/tmp"},
                    {"action": "copy_to", "host": "h", "path": "/etc/hosts", "remote": "/tmp"},
                    {"action": "copy_to", "host": "h", "path": "link", "remote": "/tmp"},
                    {"action": "copy_from", "host": "h", "path": ".git/hooks/pre-commit", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": "link", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": "..", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": "sub/..", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": ".", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": "sub/", "remote": "/x"},
                    {"action": "copy_to", "host": "h", "path": "out.txt", "remote": "-oProxyCommand=x"}):
            with self.assertRaises(ValueError, msg=bad):
                broker_tools.ssh_argv(bad, root, cwd)

    def test_a_copy_lands_only_in_the_home_even_if_the_home_changes_under_it(self):
        root = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, root)
        outside = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, outside)
        home, cwd = root / "home", root / "cwd"
        home.mkdir()
        cwd.mkdir()
        (home / "sub").mkdir()
        argv, finish = broker_tools.ssh_argv({"action": "copy_from", "host": "h", "path": "sub/got.txt", "remote": "/r"},
                                             home, cwd)
        self.assertEqual(argv[-2:], ["h:/r", str(cwd / "incoming")])
        (cwd / "incoming").write_text("fetched")
        finish()
        self.assertEqual((home / "sub" / "got.txt").read_text(), "fetched")
        # The folder checked before the copy is swapped for a link out of the home before the file is written.
        argv, finish = broker_tools.ssh_argv({"action": "copy_from", "host": "h", "path": "sub/got.txt", "remote": "/r"},
                                             home, cwd)
        shutil.rmtree(home / "sub")
        (home / "sub").symlink_to(outside)
        with self.assertRaises(ValueError):
            finish()
        self.assertEqual(list(outside.iterdir()), [])
        # A hard link to a file elsewhere is neither read nor written.
        (outside / "key").write_text("secret")
        os.link(outside / "key", home / "hard")
        with self.assertRaises(ValueError):
            broker_tools.ssh_argv({"action": "copy_to", "host": "h", "path": "hard", "remote": "/r"}, home, cwd)
        argv, finish = broker_tools.ssh_argv({"action": "copy_from", "host": "h", "path": "hard", "remote": "/r"},
                                             home, cwd)
        with self.assertRaises(ValueError):
            finish()
        self.assertEqual((outside / "key").read_text(), "secret")

    def test_a_copy_from_goes_through_the_call_and_into_the_home(self):
        home = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, home)

        async def runner(argv, cwd):
            Path(argv[-1]).write_text("fetched")
            return 0, b"", False

        with mock.patch("sys.stderr"):
            result = asyncio.run(broker_tools.call("nexus_ssh", {"action": "copy_from", "host": "hetzner2",
                                                                 "path": "got.txt", "remote": "/r"},
                                                   ai="stella", home=str(home), runner=runner))
        self.assertFalse(result["isError"])
        self.assertEqual((home / "got.txt").read_text(), "fetched")

    def test_each_call_is_one_line_in_the_server_log(self):
        async def runner(argv, cwd):
            return 0, b"ok", False

        with mock.patch("sys.stderr") as stderr:
            result = asyncio.run(broker_tools.call("nexus_github", {"args": ["pr", "list", "--repo", "o/r"]},
                                                   ai="stella", home=None, runner=runner))
            refused = asyncio.run(broker_tools.call("nexus_github", {"args": ["auth", "token"]},
                                                    ai="stella", home=None, runner=runner))
        self.assertFalse(result["isError"])
        self.assertTrue(refused["isError"])
        lines = "".join(c.args[0] for c in stderr.write.call_args_list)
        self.assertIn("nexus broker: ai=stella tool=nexus_github target=github.com command=pr list --repo o/r result=exit 0", lines)
        self.assertIn("ai=stella tool=nexus_github target=- command=- result=refused", lines)


class GrantFunctional(unittest.TestCase):
    """A push and a fetch through the grant's sockets, with a local bare repository standing in for GitHub."""

    @unittest.skipUnless(shutil.which("git") and Path("/usr/bin/nc").exists(), "requires git and /usr/bin/nc")
    def test_push_and_fetch_through_the_grant(self):
        root = Path(tempfile.mkdtemp(dir="/private/tmp" if sys.platform == "darwin" else None))
        self.addCleanup(shutil.rmtree, root)
        bare = root / "remote.git"
        subprocess.run(["git", "init", "-q", "--bare", str(bare)], check=True)
        work = root / "work"
        subprocess.run(["git", "init", "-q", "-b", "main", str(work)], check=True)
        (work / "a").write_text("a\n")
        git = ["git", "-C", str(work), "-c", "user.name=T", "-c", "user.email=t@example.invalid"]
        subprocess.run([*git, "add", "a"], check=True)
        subprocess.run([*git, "commit", "-qm", "a"], check=True)
        seen = []

        async def spawn(argv):
            seen.append(argv)
            service, repository = argv[-1].split()
            self.assertEqual(repository, "'o/r.git'")
            return await asyncio.create_subprocess_exec(service, str(bare), stdin=asyncio.subprocess.PIPE,
                                                        stdout=asyncio.subprocess.PIPE)

        async def run():
            async with GitGrant("github.com", ai="t", spawn=spawn, base=str(root)) as grant:
                env = {**os.environ, **grant.env, "GIT_CONFIG_GLOBAL": "/dev/null"}
                for args in (["push", "-q", "git@github.com:o/r.git", "main"],
                             ["fetch", "-q", "https://github.com/o/r", "main"]):
                    proc = await asyncio.create_subprocess_exec(*git, *args, env=env, stderr=asyncio.subprocess.PIPE)
                    _, err = await asyncio.wait_for(proc.communicate(), 30)
                    self.assertEqual(proc.returncode, 0, err)
                directory = grant.directory
            self.assertFalse(directory.exists())

        asyncio.run(run())
        head = subprocess.run(["git", "-C", str(bare), "rev-parse", "main"], capture_output=True, text=True).stdout
        self.assertEqual(head, subprocess.run([*git, "rev-parse", "main"], capture_output=True, text=True).stdout)
        self.assertEqual([a[-1].split()[0] for a in seen], ["git-receive-pack", "git-upload-pack"])


if __name__ == "__main__":
    unittest.main()
