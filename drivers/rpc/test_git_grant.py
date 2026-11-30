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
from nexus_rpc.git_grant import GitGrant, git_env, parse_remote, ssh_argv


class FakeGrant:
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
    def test_only_a_github_repository_over_a_named_alias(self):
        self.assertEqual(parse_remote("git@github-rowan:mas-bandwidth/stella.git"), ("github-rowan", "mas-bandwidth/stella"))
        for bad in ("git@github.com:a/../b.git", "https://github.com/a/b", "git@-x:a/b.git", "git@x:a/b c.git", ""):
            with self.assertRaises(ValueError, msg=bad):
                parse_remote(bad)

    def test_ssh_runs_one_service_for_one_repository_on_github(self):
        argv = ssh_argv("github-rowan", "mas-bandwidth/stella", "git-receive-pack")
        self.assertIn("-oHostname=github.com", argv)
        self.assertIn("-oForwardAgent=no", argv)
        self.assertEqual(argv[-2:], ["git@github-rowan", "git-receive-pack 'mas-bandwidth/stella.git'"])
        with self.assertRaises(ValueError):
            ssh_argv("github-rowan", "mas-bandwidth/stella", "sh")

    def test_the_repositorys_urls_go_to_the_grant(self):
        env = git_env(Path("/private/tmp/nexus-git-x"), "o/r")
        pairs = {(env[f"GIT_CONFIG_KEY_{i}"], env[f"GIT_CONFIG_VALUE_{i}"]) for i in range(int(env["GIT_CONFIG_COUNT"]))}
        base = "url.ext::/usr/bin/nc -U /private/tmp/nexus-git-x/%S.insteadOf"
        self.assertIn(("protocol.ext.allow", "user"), pairs)
        for url in ("git@github.com:o/r.git", "https://github.com/o/r", "https://github.com/o/r.git"):
            self.assertIn((base, url), pairs)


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
            service = argv[-1].split()[0]
            return await asyncio.create_subprocess_exec(service, str(bare), stdin=asyncio.subprocess.PIPE,
                                                        stdout=asyncio.subprocess.PIPE)

        async def run():
            async with GitGrant("git@github-test:o/r.git", spawn=spawn, base=str(root)) as grant:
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
