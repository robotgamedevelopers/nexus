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
from nexus_rpc import project_tools
from nexus_rpc.git_grant import SOCKET_ROOT, GitGrant, git_env, parse_alias, parse_repository, ssh_argv

# A conversation's vault binding: the account's nexus-secrets helper, its slot, and the AI's home.
VAULT = ("/srv/bin/nexus-secrets", "/srv/vault/stella/work", "/Users/stella/work")


def said(text, error=False):
    """A helper's answer, as tool_helper.call gives it."""
    return {"isError": error, "content": [{"type": "text", "text": text}]}


class FakeHelper:
    """tool_helper.call in place of nexus-secrets: records each call and answers `answer`."""

    def __init__(self, answer):
        self.answer, self.calls = answer, []

    def __call__(self, helper, arguments, *context, env=None):
        self.calls.append((helper, arguments, *context, env))
        return self.answer


class FakeGrant:
    directory = Path("/private/var/tmp/nexus-git-x")
    sockets = (Path("/private/var/tmp/nexus-git-x/git-upload-pack"), Path("/private/var/tmp/nexus-git-x/git-receive-pack"))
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
    def test_the_sockets_live_where_no_sandbox_writes(self):
        # /tmp and the temporary directories are written by every sandbox: a socket there could be removed by any AI
        # or reached through its grants. The grant's and the project tools' sockets live elsewhere.
        root = Path(SOCKET_ROOT).resolve()
        for shared in ("/tmp", "/private/tmp", "/var/folders", "/private/var/folders", tempfile.gettempdir()):
            shared = Path(shared).resolve()
            self.assertFalse(root == shared or shared in root.parents or root in shared.parents, (root, shared))
        self.assertEqual(GitGrant()._base, SOCKET_ROOT)
        self.assertIs(project_tools.SOCKET_ROOT, SOCKET_ROOT)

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
        env = git_env(Path("/private/var/tmp/nexus-git-x"))
        pairs = {(env[f"GIT_CONFIG_KEY_{i}"], env[f"GIT_CONFIG_VALUE_{i}"]) for i in range(int(env["GIT_CONFIG_COUNT"]))}
        base = "url.ext::/bin/sh /private/var/tmp/nexus-git-x/git-connect /private/var/tmp/nexus-git-x %S .insteadOf"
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

    def test_gh_never_reads_a_file_outside_the_home(self):
        home = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, home)
        cwd = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, cwd)
        (home / "link").symlink_to("/etc/hosts")
        for bad in (["release", "create", "v1", "/etc/hosts", "--repo", "o/r"],
                    ["release", "upload", "v1", "/etc/hosts#hosts", "--repo", "o/r"],
                    ["release", "upload", "v1", "link", "--repo", "o/r"],
                    ["release", "upload", "v1", "../../etc/hosts", "--repo", "o/r"],
                    ["release", "--repo", "o/r", "upload", "v1", "/etc/hosts"],
                    ["repo", "--repo", "o/r", "clone", "x"],
                    ["api", "user", "-Fx=@/etc/hosts"], ["pr", "create", "-F/etc/hosts"], ["pr", "create", "-dF", "/x"],
                    ["pr", "create", "-T", "/etc/hosts"], ["pr", "create", "--template=/etc/hosts"],
                    ["pr", "create", "--recover", "/etc/hosts"], ["release", "verify-asset", "v1", "/etc/hosts"],
                    ["repo", "create", "x", "--source", "/Users", "--push"], ["issue", "develop", "1", "--checkout"],
                    ["release", "create", "v1", "--notes-file=/etc/hosts"], ["api", "user", "--jq", "$ENV"],
                    ["pr", "list", "-q", "env.GH_TOKEN"], ["api", "user", "--jq=$ENV.HOME"]):
            with self.assertRaises(ValueError, msg=bad):
                broker_tools.gh_argv(bad, gh="/gh", home=home, cwd=cwd)

    def test_gh_api_is_the_work_and_never_keys_hooks_secrets_or_settings(self):
        for bad in (["api", "repos/o/r/keys"], ["api", "-X", "POST", "repos/o/r/keys", "-f", "key=x"],
                    ["api", "repos/o/r/hooks"], ["api", "-X", "POST", "repos/o/r/hooks", "-f", "name=web"],
                    ["api", "repos/o/r/actions/secrets"], ["api", "-X", "PUT", "repos/o/r/actions/secrets/X"],
                    ["api", "repos/o/r/collaborators"], ["api", "-X", "PUT", "repos/o/r/collaborators/someone"],
                    ["api", "-X", "PATCH", "repos/o/r", "-f", "visibility=public"], ["api", "-XDELETE", "repos/o/r"],
                    ["api", "--method=DELETE", "repos/o/r"], ["api", "-X", "DELETE", "repos/o/r/releases/1"],
                    ["api", "user/keys"], ["api", "-X", "POST", "user/keys", "-f", "key=x"], ["api", "user/emails"],
                    ["api", "repos/o/r/branches/main/protection"], ["api", "repos/o/r/actions/variables"],
                    ["api", "repos/o/r/environments/prod/secrets"], ["api", "repos/o/r/../../user/keys"],
                    ["api", "https://evil.example/x"], ["api", "repos/o/r/pulls", "-F", "x=1"], ["api"],
                    ["api", "graphql", "-f", "query=mutation { deleteRef(input: {refId: \"x\"}) { clientMutationId } }"],
                    ["api", "graphql", "-f", "query=mutation { a: archiveRepository(input: {}) { x } }"],
                    ["api", "graphql", "-f", "query=mutation M($x: I = {a: 1}) { deleteRef(input: $x) { x } }"],
                    ["api", "graphql", "-f", "query=mutation { ...F } fragment F on Mutation { deleteRef { x } }"],
                    ["api", "graphql", "-f", "query=subscription { x }"], ["api", "graphql", "-f", "query=mutation {"],
                    ["api", "graphql"]):
            with self.assertRaises(ValueError, msg=bad):
                broker_tools.gh_argv(bad, gh="/gh")

    def test_gh_keeps_the_work_ais_do(self):
        home = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, home)
        cwd = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, cwd)
        for good in (["pr", "create", "--repo", "o/r", "--title", "t", "--body", "- one\n- two", "--base", "main"],
                     ["pr", "view", "1", "-R", "o/r", "--json", "state", "-q", ".state"], ["pr", "list", "--repo", "o/r"],
                     ["pr", "diff", "1", "--repo", "o/r"], ["pr", "checks", "1", "--repo", "o/r"],
                     ["pr", "comment", "1", "--repo", "o/r", "--body", "cc @rowan"],
                     ["pr", "review", "1", "--repo", "o/r", "--approve", "-b", "ok"],
                     ["pr", "merge", "1", "--repo", "o/r", "--merge"], ["run", "list", "--repo", "o/r"],
                     ["run", "view", "5", "--repo", "o/r", "--log-failed"], ["run", "rerun", "5", "--repo", "o/r", "--failed"],
                     ["repo", "view", "o/r"], ["issue", "create", "--repo", "o/r", "--title", "t", "--body", "b"],
                     ["release", "view", "v1", "--repo", "o/r"], ["search", "prs", "is:open"], ["status"],
                     ["api", "repos/o/r/pulls?state=open", "--paginate", "--jq", ".[].number"],
                     ["api", "repos/{owner}/{repo}/actions/runs/5/jobs"], ["api", "user"], ["api", "search/issues?q=x"],
                     ["api", "repos/o/r/contents/src/main.cpp?ref=feature/x"], ["api", "repos/o/r/compare/main...topic"],
                     ["api", "-X", "POST", "repos/o/r/pulls/1/reviews", "-f", "event=APPROVE"],
                     ["api", "repos/o/r/pulls/1/comments/7/replies", "-f", "body=done"],
                     ["api", "repos/o/r/issues/1/comments", "-f", "body=hi"],
                     ["api", "-X", "PATCH", "repos/o/r/pulls/1", "-f", "base=main"],
                     ["api", "--method", "PUT", "repos/o/r/pulls/1/merge"],
                     ["api", "-X", "POST", "repos/o/r/releases", "-f", "tag_name=v1"],
                     ["api", "-X", "PATCH", "repos/o/r/releases/9", "-f", "draft=false"],
                     ["api", "-X", "POST", "repos/o/r/actions/runs/5/rerun"],
                     ["api", "-X", "DELETE", "repos/o/r/git/refs/heads/topic"],
                     ["api", "graphql", "-f", "query={ viewer { login } }"],
                     ["api", "graphql", "-f", "query=query($n: Int!) { repository(owner: \"o\", name: \"r\") "
                                              "{ pullRequest(number: $n) { reviewThreads(first: 9) { nodes { id } } } } }"],
                     ["api", "graphql", "-f", "query=mutation R($id: ID!) { r: resolveReviewThread(input: {threadId: $id})"
                                              " { thread { isResolved } } # deleteRef\n}", "-f", "id=T"]):
            self.assertEqual(broker_tools.gh_argv(good, gh="/gh", home=home, cwd=cwd)[1:], good, msg=good)
        (home / "dist").mkdir()
        (home / "dist" / "app.tar").write_text("tar")
        argv = broker_tools.gh_argv(["release", "create", "v1", "dist/app.tar#The app", "--title", "v1", "-n", "notes",
                                     "--repo", "o/r", "--draft"], gh="/gh", home=home, cwd=cwd)
        copy, label = argv[4].split("#")
        self.assertEqual((Path(copy).name, Path(copy).read_text(), label), ("app.tar", "tar", "The app"))
        self.assertTrue(Path(copy).is_relative_to(cwd))
        self.assertEqual(argv[1:4] + argv[5:], ["release", "create", "v1", "--title", "v1", "-n", "notes", "--repo",
                                                "o/r", "--draft"])
        argv = broker_tools.gh_argv(["release", "upload", "v1", str(home / "dist" / "app.tar"), "--clobber", "-R", "o/r"],
                                    gh="/gh", home=home, cwd=cwd)
        self.assertEqual(Path(argv[4]).read_text(), "tar")
        self.assertTrue(Path(argv[4]).is_relative_to(cwd))

    def test_a_release_file_goes_through_the_call(self):
        home = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, home)
        (home / "app.tar").write_text("tar")
        seen = []

        async def runner(argv, cwd):
            seen.append((Path(argv[4]).read_text(), Path(argv[4]).resolve().is_relative_to(Path(cwd).resolve())))
            return 0, b"", False

        with mock.patch("sys.stderr"):
            result = asyncio.run(broker_tools.call("nexus_github", {"args": ["release", "upload", "v1", "app.tar"]},
                                                   ai="stella", home=str(home), runner=runner))
        self.assertFalse(result["isError"])
        self.assertEqual(seen, [("tar", True)])

    # nexus_ssh itself (what ssh and scp run, the fleet, this machine, the home's links) is the nexus-secrets helper's,
    # one implementation for this driver and the Claude driver, tested in tools/secrets/ssh_test.go.

    def test_ssh_goes_to_the_vault_helper_as_its_ssh_action(self):
        helper = FakeHelper(said("Exit 0\nup 3 days"))
        run = {"action": "run", "host": "hetzner2", "command": "uptime"}
        with mock.patch("sys.stderr"), mock.patch.object(broker_tools, "call_helper", helper), \
                mock.patch.dict(os.environ, {"SSH_AUTH_SOCK": "/tmp/agent.sock"}):
            result = asyncio.run(broker_tools.call("nexus_ssh", run, ai="stella", home=VAULT[2], registry=VAULT))
        self.assertEqual(result, said("Exit 0\nup 3 days"))
        self.assertEqual(helper.calls, [(VAULT[0], {"action": "ssh", "ssh": run}, VAULT[1], VAULT[2],
                                         {"SSH_AUTH_SOCK": "/tmp/agent.sock"})])
        # With no agent the helper starts with no environment at all; its refusal or a command's failure is the AI's.
        helper = FakeHelper(said("evil.example is not a fleet machine: name one from the registry (nova-config "
                                 "machine list).", True))
        environ = {k: v for k, v in os.environ.items() if k != "SSH_AUTH_SOCK"}
        with mock.patch("sys.stderr"), mock.patch.object(broker_tools, "call_helper", helper), \
                mock.patch.dict(os.environ, environ, clear=True):
            result = asyncio.run(broker_tools.call("nexus_ssh", {**run, "host": "evil.example"}, ai="stella",
                                                   home=VAULT[2], registry=VAULT))
        self.assertTrue(result["isError"])
        self.assertIn("not a fleet machine", result["content"][0]["text"])
        self.assertIsNone(helper.calls[0][-1])

    def test_ssh_without_a_home_or_a_registry_calls_nothing(self):
        helper = FakeHelper(said("Exit 0\n"))
        run = {"action": "run", "host": "hetzner2", "command": "x"}
        with mock.patch("sys.stderr"), mock.patch.object(broker_tools, "call_helper", helper):
            unbound = asyncio.run(broker_tools.call("nexus_ssh", run, ai="stella", home=VAULT[2], registry=None))
            homeless = asyncio.run(broker_tools.call("nexus_ssh", run, ai="stella", home=None, registry=VAULT))
        self.assertTrue(unbound["isError"])
        self.assertIn("registry", unbound["content"][0]["text"])
        self.assertTrue(homeless["isError"])
        self.assertIn("no home", homeless["content"][0]["text"])
        self.assertEqual(helper.calls, [])

    def test_a_helper_that_cannot_finish_is_a_refusal(self):
        def stuck(helper, arguments, *context, env=None):
            raise subprocess.TimeoutExpired([helper], 615)

        with mock.patch("sys.stderr"), mock.patch.object(broker_tools, "call_helper", stuck):
            result = asyncio.run(broker_tools.call("nexus_ssh", {"action": "run", "host": "hetzner2", "command": "x"},
                                                   ai="stella", home=VAULT[2], registry=VAULT))
        self.assertTrue(result["isError"])
        self.assertIn("did not finish", result["content"][0]["text"])

    def test_every_harness_with_ssh_reads_the_fleet_through_its_registry_binding(self):
        # nexus_ssh needs the conversation's registry binding (the vault the server sends with every driver's
        # "server" line, whatever the harness). Each harness kind that had nexus_ssh still gets the binding and
        # reaches a fleet machine through it; none that had no broker gains one.
        from nexus_rpc.backends import BACKENDS
        from nexus_rpc.driver import PROJECT_HARNESSES, broker_binding, project_enabled
        cwd = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, cwd)
        vault = ("/srv/bin/nexus-secrets", "/srv/vault/stella/work", str(cwd))
        self.assertEqual(set(BACKENDS), {"codex", "antigravity", "grok", "muse"})
        for harness in sorted(BACKENDS):
            for limit in (True, False):
                project = project_enabled(harness, limit, cwd, None)
                binding = broker_binding(harness, project, "stella", str(cwd), vault)
                had_ssh = harness == "codex" or (harness in PROJECT_HARNESSES and limit)
                self.assertEqual(binding is not None, had_ssh, msg=(harness, limit))
                if not binding:
                    continue
                helper = FakeHelper(said("Exit 0\nup"))
                with mock.patch("sys.stderr"), mock.patch.object(broker_tools, "call_helper", helper):
                    result = asyncio.run(broker_tools.call(
                        "nexus_ssh", {"action": "run", "host": "hetzner2", "command": "uptime"}, **binding))
                self.assertFalse(result["isError"], msg=(harness, limit, result))
                self.assertEqual([c[0:4] for c in helper.calls],
                                 [(vault[0], {"action": "ssh", "ssh": {"action": "run", "host": "hetzner2",
                                                                       "command": "uptime"}}, vault[1], vault[2])],
                                 msg=(harness, limit))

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
        self.assertIn("nexus broker: ai=stella tool=nexus_github target=github.com command=pr list result=exit 0", lines)
        self.assertIn("ai=stella tool=nexus_github target=- command=- result=refused", lines)

    def test_the_log_names_the_operation_never_its_arguments(self):
        home = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, home)

        async def runner(argv, cwd):
            return 0, b"ok", False

        async def ssh(arguments, registry):
            # The helper ran a fleet machine's call, and refused another's.
            if arguments["host"] == "hetzner2":
                return said("Exit 0\nok")
            return said(f"{arguments['host']} is not a fleet machine: name one from the registry.", True)

        calls = [("nexus_github", {"args": ["api", "repos/o/r/issues/1/comments?per_page=SECRET4", "-f",
                                            "body=SECRET1"]}),
                 ("nexus_github", {"args": ["pr", "create", "--repo", "o/r", "--title", "SECRET2", "--body", "x"]}),
                 ("nexus_github", {"args": ["status", "--org", "SECRET5"]}),
                 ("nexus_github", {"args": ["api", "repos/o/r/keys", "-H", "X: SECRET3"]}),
                 ("nexus_ssh", {"action": "run", "host": "hetzner2", "command": "echo SECRET6"}),
                 ("nexus_ssh", {"action": "run", "host": "SECRET7", "command": "echo x"})]
        with mock.patch("sys.stderr") as stderr:
            for name, arguments in calls:
                asyncio.run(broker_tools.call(name, arguments, ai="stella", home=str(home), registry=VAULT,
                                              runner=runner, ssh=ssh))
        lines = "".join(c.args[0] for c in stderr.write.call_args_list)
        self.assertNotIn("SECRET", lines)
        for line in ("tool=nexus_github target=github.com command=api POST repos/o/r/issues/1/comments result=exit 0",
                     "tool=nexus_github target=github.com command=pr create result=exit 0",
                     "tool=nexus_github target=github.com command=status result=exit 0",
                     "tool=nexus_github target=- command=- result=refused",
                     "tool=nexus_ssh target=hetzner2 command=run result=exit 0",
                     "tool=nexus_ssh target=- command=- result=refused"):
            self.assertIn(line, lines)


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
