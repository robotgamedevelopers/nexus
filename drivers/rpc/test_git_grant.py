"""The Codex permission profile an AI's commands run under, and the GitHub grant its git reaches through the driver."""
import asyncio
import io
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import codex_account
from nexus_rpc import broker_tools
from nexus_rpc import project_tools
from nexus_rpc.git_grant import (CODEX_SOCKET_ROOT_MAX, GITHUB_URLS, SOCKET_ROOT, SOCKET_ROOT_MAX, GitGrant, GitRoute,
                                 codex_socket_root, socket_root, git_env, git_error, parse_alias, parse_repository, parse_route,
                                 parse_routes, split_request, ssh_argv)

MAS = "git-mas.tailbd3740.ts.net"
MAS_ROUTE = json.dumps({"host": MAS, "user": "git", "port": 22, "host_key": MAS, "alias": "git-mas-rowan",
                        "repository": "mas-bandwidth/rowan"})
MAS_EXTRA = json.dumps({"host": MAS, "user": "git", "port": 22, "host_key": MAS, "alias": "git-mas-rowan",
                        "repositories": ["mas-bandwidth/ideas", "robotgamedevelopers/*"]})
# The shared cases of git hosts and their routes (tests/policy/git_host_cases.json), answered by the launcher, the
# server rules and both drivers.
CASES = json.loads((Path(__file__).resolve().parent.parent.parent / "tests/policy/git_host_cases.json").read_text())


FLEET = [("hetzner2", "100.64.0.2"), ("mini-m5", "100.64.0.3"), ("h", ""), ("studio", "100.64.0.1")]


def registry(context, arguments):
    """nexus_registry's answer to machine list --json, as nova-config prints it."""
    assert arguments == {"args": ["machine", "list", "--json"]}
    items = [{"fields": {"name": name, "address": address}} for name, address in FLEET]
    return {"isError": False, "content": [{"type": "text", "text": json.dumps({"result": {"status": "ok"},
                                                                               "items": items})}]}


JOB = "0123456789abcdef"


def fleet_ssh_argv(arguments, home, cwd, tmp=()):
    """ssh_argv with FLEET as the registry's machines, and studio as this machine; a run gets the job id JOB, as
    broker_tools.call gives one."""
    if arguments.get("action") == "run":
        arguments = {"job": JOB, **arguments}
    return broker_tools.ssh_argv(arguments, home, cwd, machines=FLEET, local=lambda host: host.startswith("studio"),
                                 tmp=tmp)


class FakeGrant:
    directory = Path("/private/var/tmp/nexus-git-x")
    helper = Path("/private/var/tmp/nexus-git-501")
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
            self.assertEqual(access[json.dumps(str(git / "commondir"))], '"read"')
            self.assertEqual(access[json.dumps(str(self.cwd.resolve() / ".mcp.json"))], '"read"')
            self.assertEqual(access[json.dumps(str(self.cwd.resolve() / ".claude"))], '"read"')

    def test_the_ai_has_its_own_writable_tmpdir(self):
        command = self.command()
        self.assertEqual(self.filesystem(command)[json.dumps(str(self.tmp.resolve()))], '"write"')
        # The shared temporary directories, the login's own among them, are none, never write (owner's sweep,
        # 2026-11-30: a stale scratchpad there held the person's keys, readable by every AI).
        user = self.tmp.parent.resolve() / "user" / "T"
        with mock.patch.object(codex_account, "user_temp_dir", return_value=user):
            access = self.filesystem(self.command())
        for shared in (user, user.parent, Path("/tmp").resolve(), Path("/private/tmp").resolve()):
            self.assertEqual(access[json.dumps(str(shared))], '"none"', shared)
        self.assertEqual(access[json.dumps(str(self.tmp.resolve()))], '"write"')
        self.assertEqual({v for k, v in access.items() if ".ssh" in k}, {'"none"'}, "no ~/.ssh file is read")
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
        # The login's helper directory, which every URL names, is read and never written.
        self.assertEqual(self.filesystem(command)[json.dumps(str(FakeGrant.helper))], '"read"')

    def test_a_limited_ai_runs_git_without_the_persons_gitconfig(self):
        self.assertNotIn("GIT_CONFIG_GLOBAL", setting(self.command(), "shell_environment_policy.set="))
        self.assertIn('GIT_CONFIG_GLOBAL="/dev/null"', setting(self.command(limited=True), "shell_environment_policy.set="))

    def test_codex_git_grant_lives_under_nexus_git_and_escapes_tmp_glob_none(self):
        # re-439b2ed2: Codex's profile emits "/private/var/tmp/**"="none" after all grants, so a GitGrant under
        # /var/tmp has git-connect denied ("Operation not permitted"). Under ~/.nexus/git, ~/.nexus has only a plain
        # "none" and the specific "read" entries on the grant directory and helper win, with resolved unix_sockets.
        slash_tmp = self.cwd.parent / "s_tmp"
        var_tmp = self.cwd.parent / "v_tmp"
        slash_tmp.mkdir()
        var_tmp.mkdir()
        with mock.patch("nexus_rpc.git_grant.CODEX_SOCKET_ROOT_MAX", 4096), \
                mock.patch("nexus_rpc.codex_account.SHARED_TMP_ROOTS", (str(slash_tmp), str(var_tmp))):
            base = codex_socket_root(environ={}, home=self.operator)
            async def build_profile():
                async with GitGrant("github.com", ai="emma", spawn=mock.AsyncMock(), base=base) as grant:
                    cmd = self.command(git_grant=grant)
                    return grant.directory, grant.helper, grant.sockets, cmd

            directory, helper, sockets, command = asyncio.run(build_profile())
        git_root = (self.operator / ".nexus" / "git").resolve()
        self.assertTrue(directory.resolve().is_relative_to(git_root), (directory, git_root))
        self.assertTrue(helper.resolve().is_relative_to(git_root), (helper, git_root))
        access = self.filesystem(command)
        self.assertEqual(access[json.dumps(str(directory.resolve()))], '"read"')
        self.assertEqual(access[json.dumps(str(helper.resolve()))], '"read"')
        self.assertEqual(access[json.dumps(str((self.operator / ".nexus").resolve()))], '"none"')
        glob_nones = [Path(k.strip('"')[:-3]) for k, v in access.items()
                      if v == '"none"' and k.strip('"').endswith("/**")]
        self.assertTrue(glob_nones, access)
        for p in (directory.resolve(), helper.resolve()):
            self.assertFalse(any(p.is_relative_to(g) for g in glob_nones), (p, glob_nones))
        net_sockets = setting(command, f"permissions.{codex_account.PROFILE}.network.unix_sockets=")
        for sock in sockets:
            self.assertIn(f'{json.dumps(str(sock.resolve()))}="allow"', net_sockets)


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

    def test_codex_socket_root_prefers_nexus_git_and_respects_length_and_safety(self):
        parent = Path(tempfile.mkdtemp(prefix="cx")).resolve()
        self.addCleanup(shutil.rmtree, parent, True)
        with mock.patch("nexus_rpc.git_grant.CODEX_SOCKET_ROOT_MAX", 4096):
            home = parent / "u"
            home.mkdir(mode=0o700)
            expected_git = str((home / ".nexus" / "git").resolve())
            # Configured NEXUS_SOCKET_ROOT outside /tmp and /var/tmp is honored; one inside /var/tmp or /tmp falls
            # back to ~/.nexus/git.
            with mock.patch("nexus_rpc.git_grant.socket_root", return_value="/srv/nx-sock"):
                self.assertEqual(codex_socket_root(environ={"NEXUS_SOCKET_ROOT": "/srv/nx-sock"}, home=home),
                                 "/srv/nx-sock")
            with mock.patch("nexus_rpc.git_grant.socket_root", return_value="/var/tmp/nx-sock"):
                self.assertEqual(codex_socket_root(environ={"NEXUS_SOCKET_ROOT": "/var/tmp/nx-sock"}, home=home),
                                 expected_git)
            self.assertEqual(codex_socket_root(environ={}, home=home), expected_git)
            self.assertEqual(os.stat(home / ".nexus").st_mode & 0o777, 0o700)
            self.assertEqual(os.stat(home / ".nexus" / "git").st_mode & 0o777, 0o700)
            # An existing non-symlink dir with wider mode is tightened to 0700; a symlink is refused.
            (home / ".nexus" / "git").chmod(0o755)
            self.assertEqual(codex_socket_root(environ={}, home=home), expected_git)
            self.assertEqual(os.stat(home / ".nexus" / "git").st_mode & 0o777, 0o700)
            sym_home = parent / "sym"
            (sym_home / ".nexus").mkdir(parents=True)
            (sym_home / ".nexus" / "git").symlink_to(parent)
            with self.assertRaisesRegex(ValueError, "not a real directory"):
                codex_socket_root(environ={}, home=sym_home)
        # Overlong home/.nexus/git (> 52 bytes) falls back to SOCKET_ROOT so socket sun_path < 104 always holds.
        long_home = parent / ("h" * (CODEX_SOCKET_ROOT_MAX + 5))
        self.assertEqual(codex_socket_root(environ={}, home=long_home), SOCKET_ROOT)

    def test_a_socket_root_given_is_short_absolute_and_there_or_refused(self):
        # A fleet runner's job cannot write /var/tmp (Glenn, 2026-12-03: "jobs write only their own work dir"), so it
        # names a root of its own (NEXUS_SOCKET_ROOT). Unset or empty is /var/tmp; a root given that cannot hold the
        # sockets is refused, loudly, never quietly replaced by /var/tmp.
        self.assertEqual(socket_root(None), "/var/tmp")
        self.assertEqual(socket_root(""), "/var/tmp")
        for refused, why in (("/", "absolute directory other than /"), ("relative/s", "absolute directory"),
                             ("/" + "a" * SOCKET_ROOT_MAX, "longer than"), ("/nexus-no-such-dir", "not a directory")):
            with self.assertRaisesRegex(ValueError, why, msg=refused):
                socket_root(refused)
        # The planted roots are in the test's own temporary directory, never a literal /tmp; its path may be longer than
        # SOCKET_ROOT_MAX (macOS's /var/folders), so the length rule, tested above, is lifted for these.
        parent = tempfile.mkdtemp(prefix="r")
        self.addCleanup(shutil.rmtree, parent, True)
        with mock.patch("nexus_rpc.git_grant.SOCKET_ROOT_MAX", 4096):
            good = os.path.join(parent, "s")
            os.mkdir(good, 0o700)
            self.assertEqual(socket_root(good + "/", shared=[]), good)
            # planted: each way a root a sandbox could write or replace is refused, by its reason
            os.chmod(good, 0o770)
            with self.assertRaisesRegex(ValueError, "writable by its group or by everyone"):
                socket_root(good, shared=[])
            os.chmod(good, 0o702)
            with self.assertRaisesRegex(ValueError, "writable by its group or by everyone"):
                socket_root(good, shared=[])
            os.chmod(good, 0o700)
            with self.assertRaisesRegex(ValueError, "which every AI's sandbox can write"):
                socket_root(good, shared=[parent])  # inside a directory the sandboxes write
            with self.assertRaisesRegex(ValueError, "which every AI's sandbox can write"):
                socket_root(good, environ={"TMPDIR": parent}, shared=None)  # inside TMPDIR
            link = os.path.join(parent, "link")
            os.symlink(good, link)
            with self.assertRaisesRegex(ValueError, "which every AI's sandbox can write"):
                socket_root(link, shared=[good])  # a link is judged by where it leads
            with mock.patch("os.getuid", return_value=os.getuid() + 1):
                with self.assertRaisesRegex(ValueError, "not owned by this user"):
                    socket_root(good, shared=[])
            # A directory as /var/tmp is on a host (root's or this user's, sticky and writable by everyone): shared,
            # never given as the root. Planted, since a fleet runner's own /var/tmp is closed to its jobs.
            os.chmod(good, 0o1777)
            with self.assertRaisesRegex(ValueError, "writable by its group or by everyone"):
                socket_root(good, shared=[])
            os.chmod(good, 0o700)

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

    def test_github_is_reached_exactly_as_before_a_second_host_existed(self):
        # The argv and the settings of a grant with no route, written out: what they were when github.com was the only
        # host. A grant with a route keeps every one of them, in place, and adds its own after.
        self.assertEqual(ssh_argv("github-rowan", "robotgamedevelopers/nexus.git", "git-upload-pack"),
                         ["/usr/bin/ssh", "-T", "-oBatchMode=yes", "-oStrictHostKeyChecking=yes",
                          "-oClearAllForwardings=yes", "-oForwardAgent=no", "-oHostname=github.com", "-p", "22",
                          "git@github-rowan", "git-upload-pack 'robotgamedevelopers/nexus.git'"])
        self.assertEqual(ssh_argv("github-rowan", "o/r", "git-receive-pack", None),
                         ssh_argv("github-rowan", "o/r", "git-receive-pack"))
        directory = Path("/private/var/tmp/nexus-git-x")
        base = "url.ext::/bin/sh /private/var/tmp/nexus-git-x/git-connect /private/var/tmp/nexus-git-x %S .insteadOf"
        plain = git_env(directory)
        expected = {"GIT_CONFIG_COUNT": str(1 + len(GITHUB_URLS)), "NEXUS_GIT_GRANT": str(directory),
                    "GIT_CONFIG_KEY_0": "protocol.ext.allow", "GIT_CONFIG_VALUE_0": "user"}
        for i, url in enumerate(("git@github.com:", "ssh://git@github.com/", "https://github.com/", "github.com:",
                                 "ssh://github.com/", "git://github.com/", "http://github.com/",
                                 "git+ssh://git@github.com/", "ssh+git://git@github.com/"), 1):
            expected[f"GIT_CONFIG_KEY_{i}"], expected[f"GIT_CONFIG_VALUE_{i}"] = base, url
        self.assertEqual(plain, expected)
        self.assertEqual(git_env(directory, None, None), plain)
        routed = git_env(directory, route=parse_route(MAS_ROUTE))
        for key, value in plain.items():
            if key != "GIT_CONFIG_COUNT":
                self.assertEqual(routed[key], value)
        for value in plain.values():
            self.assertNotIn(MAS, value)
        self.assertEqual(split_request("o/r.git"), (None, "o/r"))
        self.assertEqual(split_request("o/r.git", parse_route(MAS_ROUTE)), (None, "o/r"))

    def test_a_second_git_host_is_taken_over_for_its_ssh_urls(self):
        route = parse_route(MAS_ROUTE)
        directory = Path("/private/var/tmp/nexus-git-x")
        env = git_env(directory, route=route)
        count = int(env["GIT_CONFIG_COUNT"])
        self.assertEqual(count, 1 + len(GITHUB_URLS) + len(route.urls()))
        pairs = [(env[f"GIT_CONFIG_KEY_{i}"], env[f"GIT_CONFIG_VALUE_{i}"]) for i in range(count)]
        base = (f"url.ext::/bin/sh /private/var/tmp/nexus-git-x/git-connect /private/var/tmp/nexus-git-x %S @{MAS}/"
                ".insteadOf")
        # Every way git spells an ssh URL there, the user and the port the list gives; each rewritten to name the host
        # before the repository, so the driver knows which host was asked for from the rewrite, not from the helper.
        for url in (f"git@{MAS}:", f"ssh://git@{MAS}/", f"{MAS}:", f"ssh://{MAS}/", f"ssh://git@{MAS}:22/",
                    f"ssh://{MAS}:22/", f"git+ssh://git@{MAS}/", f"ssh+git://git@{MAS}/"):
            self.assertIn((base, url), pairs)
        self.assertEqual([value for key, value in pairs if MAS in key], list(route.urls()))
        # Nothing of another host, and no https: the host is reached by ssh alone.
        for key, value in pairs:
            if MAS in value:
                self.assertEqual(key, base)
                self.assertFalse(value.startswith("http"))
        # Another user and port are the route's, never git and 22 by default.
        alt = GitRoute("git.alt.example", "forge", 2222, "git-alt", "alt-rowan", "team/tool.kit")
        self.assertIn("forge@git.alt.example:", alt.urls())
        self.assertIn("ssh://forge@git.alt.example:2222/", alt.urls())
        self.assertNotIn("git@git.alt.example:", alt.urls())

    def test_ssh_to_a_second_host_is_the_lists_address_user_port_and_pinned_key_on_the_ais_alias(self):
        route = parse_route(MAS_ROUTE)
        self.assertEqual(ssh_argv("github-rowan", "mas-bandwidth/rowan.git", "git-receive-pack", route),
                         ["/usr/bin/ssh", "-T", "-oBatchMode=yes", "-oStrictHostKeyChecking=yes",
                          "-oClearAllForwardings=yes", "-oForwardAgent=no", f"-oHostname={MAS}",
                          f"-oHostKeyAlias={MAS}", "-p", "22", "git@git-mas-rowan",
                          "git-receive-pack 'mas-bandwidth/rowan.git'"])
        # The AI's alias for that host, never its github one; nothing names github.com.
        for part in ssh_argv("github-rowan", "mas-bandwidth/rowan", "git-upload-pack", route):
            self.assertNotIn("github", part)
        alt = GitRoute("git.alt.example", "forge", 2222, "git-alt", "alt-rowan", "team/tool.kit")
        argv = ssh_argv("github.com", "team/tool.kit", "git-upload-pack", alt)
        self.assertEqual(argv[6:], ["-oHostname=git.alt.example", "-oHostKeyAlias=git-alt", "-p", "2222",
                                    "forge@alt-rowan", "git-upload-pack 'team/tool.kit.git'"])
        with self.assertRaises(ValueError):
            ssh_argv("github.com", "mas-bandwidth/rowan", "sh", route)
        with self.assertRaises(ValueError):
            ssh_argv("github.com", "mas-bandwidth/../rowan", "git-upload-pack", route)

    def test_only_the_route_the_server_gave_is_a_host_the_walled_side_can_name(self):
        route = parse_route(MAS_ROUTE)
        self.assertEqual(split_request(f"@{MAS}/mas-bandwidth/rowan.git", route), (route, "mas-bandwidth/rowan"))
        self.assertEqual(split_request(f"@{MAS}/mas-bandwidth/rowan", route), (route, "mas-bandwidth/rowan"))
        # The route is the AI's home and nothing else on that host: another repository its alias's key can read, a
        # sibling under the same owner or one that differs only in case, is refused by name before any ssh (Johnny,
        # 2026-12-10, on #1338: "the rpc grant fetches any repository on the routed host").
        for asked in (f"@{MAS}/mas-bandwidth/other", f"@{MAS}/mas-bandwidth/other.git", f"@{MAS}/mas-bandwidth/Rowan",
                      f"@{MAS}/mas-bandwidth/rowan-tools", f"@{MAS}/other/rowan", f"@{MAS}/mas-bandwidth/rowa"):
            with self.assertRaises(ValueError, msg=asked):
                split_request(asked, route)
        # Any other host, however spelled, and any host at all for a driver with no route: refused.
        for asked in ("@git.example.net/o/r", "@github.com/o/r", f"@{MAS}.evil.example/o/r", f"@{MAS.upper()}/o/r",
                      f"@{MAS}", f"@{MAS}/", "@/o/r", "@", f"@-oProxyCommand=id/o/r", f"@{MAS}:22/o/r",
                      f"@git@{MAS}/o/r", f"@{MAS}/o/../r", f"@{MAS}/o/r x", f"@{MAS}/a/b/c"):
            with self.assertRaises(ValueError, msg=asked):
                split_request(asked, route)
        for asked in (f"@{MAS}/mas-bandwidth/rowan.git", "@github.com/o/r"):
            with self.assertRaises(ValueError, msg=asked):
                split_request(asked, None)

    def test_a_route_is_the_launchers_whole_object_or_refused(self):
        route = parse_route(MAS_ROUTE)
        self.assertEqual((route.host, route.user, route.port, route.host_key, route.alias, route.repository),
                         (MAS, "git", 22, MAS, "git-mas-rowan", "mas-bandwidth/rowan"))
        good = json.loads(MAS_ROUTE)
        for change in ({"host": "github.com"}, {"host": "-oProxyCommand=id"}, {"host": "Git-Mas.example"},
                       {"host": "a..b"}, {"host": ""}, {"host_key": "-oProxyCommand=id"}, {"host_key": ""},
                       {"alias": "-oProxyCommand=id"}, {"alias": "git@x"}, {"alias": ""}, {"user": "-l"},
                       {"user": "git user"}, {"user": ""}, {"port": 0}, {"port": 65536}, {"port": "22"},
                       {"port": True}, {"port": 22.0}, {"repository": "o/../r"}, {"repository": "o"},
                       {"repository": 7}, {"key": "/Users/x/.ssh/id"}):
            with self.assertRaises(ValueError, msg=str(change)):
                parse_route(json.dumps({**good, **change}))
        for missing in good:
            with self.assertRaises(ValueError, msg=missing):
                parse_route(json.dumps({k: v for k, v in good.items() if k != missing}))
        for text in ("", "[]", "null", "{", '"x"', None):
            with self.assertRaises(ValueError, msg=str(text)):
                parse_route(text)

    def test_every_github_url_goes_to_the_grant(self):
        env = git_env(Path("/private/var/tmp/nexus-git-x"))
        pairs = {(env[f"GIT_CONFIG_KEY_{i}"], env[f"GIT_CONFIG_VALUE_{i}"]) for i in range(int(env["GIT_CONFIG_COUNT"]))}
        base = "url.ext::/bin/sh /private/var/tmp/nexus-git-x/git-connect /private/var/tmp/nexus-git-x %S .insteadOf"
        self.assertIn(("protocol.ext.allow", "user"), pairs)
        # Every way git spells a GitHub URL goes to the grant, never to ssh in the wall, which has no key and cannot
        # read ~/.ssh/known_hosts (Johnny, 2026-12-01: "hostkeys_foreach failed for ~/.ssh/known_hosts").
        for url in ("git@github.com:", "https://github.com/", "ssh://git@github.com/", "github.com:",
                    "ssh://github.com/", "git://github.com/", "http://github.com/", "git+ssh://git@github.com/",
                    "ssh+git://git@github.com/"):
            self.assertIn((base, url), pairs)


class ExtraRoutes(unittest.TestCase):
    """Extra routes beside the home (--git-host with repositories, given once each): read whole or refused whole, and
    each connection's repository decided against every route before any ssh, as the shared cases say; the Claude
    driver answers the same cases (drivers/claude/test/unit/git-grant.test.ts)."""

    def test_the_shared_requests_are_reached_or_refused_as_the_cases_say(self):
        routes = parse_routes(CASES["route_requests"]["routes"])
        reached = refused = 0
        for case in CASES["route_requests"]["asks"]:
            with self.subTest(asked=case["asked"]):
                if "refused" in case:
                    refused += 1
                    with self.assertRaises(ValueError) as caught:
                        split_request(case["asked"], routes)
                    self.assertIn(case["refused"], str(caught.exception))
                else:
                    reached += 1
                    route, repository = split_request(case["asked"], routes)
                    self.assertEqual((route.host, repository), (case["host"], case["repository"]))
                    # The ssh is the route's host, on its alias, for exactly the repository decided.
                    argv = ssh_argv("github-rowan", repository, "git-upload-pack", route)
                    self.assertEqual(argv[-1], f"git-upload-pack '{case['repository']}.git'")
                    self.assertIn("-oHostname=" + case["host"], argv)
        self.assertGreaterEqual(reached, 8)
        self.assertGreaterEqual(refused, 30)

    def test_a_set_of_routes_that_does_not_read_is_refused_whole(self):
        for texts in CASES["bad_routes"]:
            with self.subTest(routes=texts), self.assertRaises(ValueError):
                parse_routes(texts)
        # The home's route alone reads exactly as it did.
        (home,) = parse_routes([MAS_ROUTE])
        self.assertEqual((home.repository, home.repositories), ("mas-bandwidth/rowan", None))
        self.assertEqual(parse_routes([]), ())
        self.assertEqual(parse_routes(None), ())

    def test_the_home_route_alone_is_unchanged_by_extra_routes(self):
        # Without an extra route, a sibling of the home on its host is refused as it always was.
        home = parse_routes([MAS_ROUTE])
        with self.assertRaisesRegex(ValueError, "Not this AI's home on that git host."):
            split_request(f"@{MAS}/mas-bandwidth/ideas", home)
        both = parse_routes([MAS_ROUTE, MAS_EXTRA])
        self.assertEqual(split_request(f"@{MAS}/mas-bandwidth/ideas", both)[1], "mas-bandwidth/ideas")
        self.assertEqual(split_request(f"@{MAS}/mas-bandwidth/rowan", both)[1], "mas-bandwidth/rowan")
        # github.com's bare names are github.com's, routes or none.
        self.assertEqual(split_request("o/r.git", both), (None, "o/r"))

    def test_two_routes_to_one_host_rewrite_its_urls_once(self):
        directory = Path("/private/var/tmp/nexus-git-x")
        one = git_env(directory, route=parse_routes([MAS_ROUTE]))
        both = git_env(directory, route=parse_routes([MAS_ROUTE, MAS_EXTRA]))
        self.assertEqual(one, both)
        alt = json.dumps({"host": "git.alt.example", "user": "forge", "port": 2222, "host_key": "git-alt",
                          "alias": "alt-rowan", "repositories": ["team/*"]})
        three = git_env(directory, route=parse_routes([MAS_ROUTE, MAS_EXTRA, alt]))
        self.assertEqual(int(three["GIT_CONFIG_COUNT"]), int(one["GIT_CONFIG_COUNT"]) + 8)
        self.assertIn("ssh://forge@git.alt.example:2222/", three.values())

    def test_the_driver_takes_git_host_once_per_route(self):
        from nexus_rpc import driver
        self.assertIn("parse_routes(args.git_host)", Path(driver.__file__).read_text())


class GrantClose(unittest.TestCase):
    """The grant's close at a turn's end is bounded: a connection whose ssh to github.com never ends (a stalled network)
    holds Server.wait_closed for ever from Python 3.12, so a driver whose input ended never exited (docs/driver-protocol.md
    rule 9). No socket and no real time: fake servers and a fake ssh, and CLOSE_LIMIT 0."""

    def test_a_connection_that_never_ends_does_not_hold_the_close(self):
        from nexus_rpc import git_grant

        class Server:
            closed = False

            def close(self):
                self.closed = True

            async def wait_closed(self):
                await asyncio.Event().wait()    # a handler that never ends, as a hung ssh holds one

        class Ssh:
            returncode = None
            killed = 0

            def kill(self):
                self.killed += 1

        async def run():
            grant = GitGrant("github.com", ai="t")
            servers, hung, ended = [Server(), Server()], Ssh(), Ssh()
            ended.returncode = 0
            grant._servers, grant._procs = list(servers), {hung, ended}
            closing = asyncio.ensure_future(grant.__aexit__(None, None, None))
            for _ in range(50):
                if closing.done():
                    break
                await asyncio.sleep(0)
            done = closing.done()
            if not done:
                closing.cancel()
                await asyncio.gather(closing, return_exceptions=True)
            return done, servers, hung, ended, grant

        err = io.StringIO()
        with mock.patch.object(git_grant, "CLOSE_LIMIT", 0), mock.patch.object(sys, "stderr", err):
            done, servers, hung, ended, grant = asyncio.run(run())
        self.assertTrue(done, "the grant's close waited on a connection that never ends")
        self.assertTrue(all(server.closed for server in servers))
        self.assertEqual((hung.killed, ended.killed), (1, 0))
        self.assertEqual(grant._servers, [])
        self.assertEqual(err.getvalue().splitlines(),
                         ["nexus broker: ai=t tool=git target=github.com command=close result=1 connection(s) still open "
                          "0 s after the grant closed, their ssh to github.com not ended: killed"])


class GrantRefusal(unittest.TestCase):
    """A connection the driver ends before ssh said anything ends the AI's git at once. git-connect's printf|cat|nc -U
    gives git nothing when the driver closes the socket, and git waits for the host's first line for ever (Johnny,
    2026-12-10, on #1338: any AI could cause it with a name the grant refuses). The driver answers one Git error
    packet ("ERR <why>", which git reads before anything else and dies on), so git ends, its pipe closes, and the helper
    ends with it. No socket and no real time: a fed StreamReader, a writer that keeps what it was given, a fake ssh."""

    class Writer:
        def __init__(self):
            self.data, self.closed = b"", False

        def write(self, data):
            self.data += data

        async def drain(self):
            pass

        def close(self):
            self.closed = True

    def serve(self, asked, spawn=None, route=MAS_ROUTE):
        async def run():
            routes = parse_routes(route if isinstance(route, list) else [route]) if route else None
            grant = GitGrant("github-rowan", ai="t", spawn=spawn, route=routes)
            reader = asyncio.StreamReader()
            reader.feed_data(asked + b"\n")
            reader.feed_eof()
            writer = self.Writer()
            with mock.patch.object(sys, "stderr", io.StringIO()):
                await grant._serve("git-upload-pack", reader, writer)
            return writer
        return asyncio.run(run())

    @staticmethod
    def packet(text):
        body = text.encode() + b"\n"
        return b"%04x" % (len(body) + 4) + body

    def test_a_refused_name_is_one_git_error_packet_then_the_end(self):
        def spawn(argv):
            raise AssertionError("no ssh for a refused name")
        for asked, why in ((f"@{MAS}/mas-bandwidth/other".encode(), "Not this AI's home on that git host."),
                           (b"@git.example.net/o/r", "Unknown git host."), (b"o/../r", "Invalid GitHub repository."),
                           (b"\xff", "Invalid GitHub repository.")):
            writer = self.serve(asked, spawn)
            self.assertEqual(writer.data, self.packet("ERR nexus: refused: " + why), asked)
            self.assertTrue(writer.closed)
        other = "Not a repository this AI's routes reach on that git host."
        for asked, why in ((f"@{MAS}/mas-bandwidth/other".encode(), other),
                           (f"@{MAS}/robotgamedevelopers-evil/nexus".encode(), other),
                           (f"@{MAS}/robotgamedevelopers/%2e%2e".encode(), "Invalid GitHub repository.")):
            writer = self.serve(asked, spawn, route=[MAS_ROUTE, MAS_EXTRA])
            self.assertEqual(writer.data, self.packet("ERR nexus: refused: " + why), asked)
            self.assertTrue(writer.closed)

    def test_an_ssh_that_ends_before_any_answer_is_one_git_error_packet(self):
        class Out:
            async def read(self, n):
                return b""

        class Ssh:
            returncode = None

            def __init__(self):
                self.stdin, self.stdout = mock.Mock(drain=mock.AsyncMock()), Out()

            async def wait(self):
                self.returncode = 255
                return 255

        async def spawn(argv):
            return Ssh()
        writer = self.serve(f"@{MAS}/mas-bandwidth/rowan".encode(), spawn)
        self.assertEqual(writer.data, self.packet("ERR nexus: the git host's ssh ended with exit 255 before any answer"))
        self.assertTrue(writer.closed)

    def test_an_ssh_that_answered_is_passed_through_untouched(self):
        class Out:
            chunks = [b"0000"]

            async def read(self, n):
                return self.chunks.pop(0) if self.chunks else b""

        class Ssh:
            returncode = None

            def __init__(self):
                self.stdin, self.stdout = mock.Mock(drain=mock.AsyncMock()), Out()

            async def wait(self):
                self.returncode = 128
                return 128

        async def spawn(argv):
            return Ssh()
        writer = self.serve(f"@{MAS}/mas-bandwidth/rowan".encode(), spawn)
        self.assertEqual(writer.data, b"0000")


class Broker(unittest.TestCase):
    """nexus_github and nexus_ssh: what they run, and what they refuse, with no process started."""

    def test_a_native_bus_ai_is_named_in_the_log(self):
        # Johnny (Grok) and Aurora (Muse) have no --bus-sender; their calls were logged ai=- on Studio, 2026-11-29.
        from types import SimpleNamespace
        from nexus_rpc.driver import ai_name
        self.assertEqual(ai_name(SimpleNamespace(bus_sender="stella@studio", tool_principal="x")), "stella")
        self.assertEqual(ai_name(SimpleNamespace(bus_sender=None, tool_principal="johnny")), "johnny")
        self.assertEqual(ai_name(SimpleNamespace()), "")

    def test_the_tools_come_from_the_one_file_the_claude_driver_reads_too(self):
        served = json.loads(Path(broker_tools.__file__).with_name("tools.json").read_text())
        self.assertEqual(broker_tools.TOOLS, [{"name": name, "description": served[name]["description"],
                                               "inputSchema": served[name]["inputSchema"]}
                                              for name in ("nexus_github", "nexus_ssh")])
        self.assertEqual(broker_tools.NAMES, {"nexus_github", "nexus_ssh"})

    def test_mcp_call_runs_one_call_from_standard_input(self):
        # The Claude driver's way in (drivers/claude/src/broker.ts): no process starts; the call is a fake.
        import io
        calls = []

        async def fake(name, arguments, **binding):
            calls.append((name, arguments, binding))
            return broker_tools.text(0, b"ok")

        def run(request):
            out = io.StringIO()
            body = request if isinstance(request, bytes) else json.dumps(request).encode()
            self.assertEqual(broker_tools.mcp_call(io.BytesIO(body), out, call_tool=fake), 0)
            return json.loads(out.getvalue())

        result = run({"name": "nexus_ssh", "arguments": {"action": "run", "host": "h", "command": "true"},
                      "ai": "rowan", "home": "/w/rowan", "registry": ["/b/nexus-secrets", "/s/store", "/w/rowan"]})
        self.assertEqual(result, {"content": [{"type": "text", "text": "Exit 0\nok"}], "isError": False})
        self.assertEqual(calls, [("nexus_ssh", {"action": "run", "host": "h", "command": "true"},
                                  {"ai": "rowan", "home": "/w/rowan",
                                   "registry": ("/b/nexus-secrets", "/s/store", "/w/rowan")})])
        calls.clear()
        run({"name": "nexus_ssh", "arguments": {"action": "run", "host": "h", "command": "true"},
             "ai": "rowan", "home": "/w/rowan", "registry": ["/b/nexus-secrets", "/s/store", "/w/rowan"],
             "tmp": ["/tmp/ai-a", "/private/tmp/nx-12345678"]})
        self.assertEqual(calls, [("nexus_ssh", {"action": "run", "host": "h", "command": "true"},
                                  {"ai": "rowan", "home": "/w/rowan",
                                   "registry": ("/b/nexus-secrets", "/s/store", "/w/rowan"),
                                   "tmp": ("/tmp/ai-a", "/private/tmp/nx-12345678")})])
        calls.clear()
        run({"name": "nexus_github", "arguments": {"args": ["pr", "list"]}, "ai": "", "home": "", "registry": None})
        self.assertEqual(calls, [("nexus_github", {"args": ["pr", "list"]}, {"ai": "", "home": None, "registry": None})])
        calls.clear()
        for bad in ({"name": "project_shell", "ai": "a", "home": "/h"}, {"name": "nexus_ssh", "ai": 1, "home": "/h"},
                    {"name": "nexus_ssh", "ai": "a", "home": "relative"}, [], b"{not json",
                    {"name": "nexus_ssh", "ai": "a", "home": "/h", "registry": ["relative"]},
                    {"name": "nexus_ssh", "ai": "a", "home": "/h", "tmp": ["relative"]},
                    {"name": "nexus_ssh", "ai": "a", "home": "/h", "tmp": "/not-a-list"},
                    b" " * (broker_tools.CALL_LIMIT + 1)):
            self.assertTrue(run(bad)["isError"], bad)
        self.assertEqual(calls, [])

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
                    ["release", "create", "v1", "--notes-file=/etc/hosts"],
                    ["pr", "comment", "1", "--repo", "o/r", "--body", "hi", "--attach", "/etc/hosts"],
                    ["pr", "comment", "1", "--repo", "o/r", "--body", "hi", "--attach=/etc/hosts"],
                    ["pr", "view", "1", "--repo", "evil.host/o/r"],
                    ["pr", "view", "1", "-Revil.host/o/r"],
                    ["search", "prs", "-R", "evil.host/o/r", "is:open"],
                    ["pr", "view", "--repo", "o/r", "https://github.com/other/repo/pull/1"],
                    ["issue", "view", "--repo", "o/r", "http://evil.example/issues/1"],
                    ["pr", "view", "--repo", "o/r", "--", "https://github.com/other/repo/pull/1"],
                    ["pr", "view", "1", "--repo", "o/r", "--web"], ["pr", "view", "1", "--repo", "o/r", "-w"],
                    ["pr", "comment", "1", "--repo", "o/r", "--editor"], ["pr", "comment", "1", "--repo", "o/r", "-e"],
                    ["run", "list", "--repo", "o/r", "-w", "ci"], ["run", "list", "--repo", "o/r", "-e", "push"],
                    ["api", "user", "--jq", "$ENV"],
                    ["pr", "list", "-q", "env.GH_TOKEN"], ["api", "user", "--jq=$ENV.HOME"]):
            with self.assertRaises(ValueError, msg=bad):
                broker_tools.gh_argv(bad, gh="/gh", home=home, cwd=cwd)

    def test_gh_takes_at_me_for_author_and_assignee_only(self):
        # gh's own spelling of "my login" (2026-12-01, Emma: --author @me was refused as an @file). Exactly @me, and only
        # as the value of --author, --assignee, -A or -a: any other @ argument is still a file gh would read.
        for good in (["pr", "list", "--repo", "o/r", "--author", "@me"], ["pr", "list", "--repo", "o/r", "--author=@me"],
                     ["issue", "list", "--repo", "o/r", "--assignee", "@me"], ["issue", "list", "-R", "o/r", "-a", "@me"],
                     ["pr", "list", "-R", "o/r", "-A", "@me"], ["search", "prs", "--assignee=@me", "is:open"],
                     ["pr", "create", "--repo", "o/r", "--title", "t", "--body", "b", "--assignee", "@me"]):
            self.assertEqual(broker_tools.gh_argv(good, gh="/gh")[1:], good, msg=good)
        for bad in (["pr", "list", "--repo", "o/r", "--author", "@me/x"], ["pr", "list", "--author", "@/etc/hosts"],
                    ["pr", "list", "--search", "@me"], ["pr", "view", "@me"], ["api", "user", "-f", "x=@me"],
                    ["pr", "list", "--label=@me"], ["pr", "list", "--author", "x", "@me"],
                    ["api", "user", "-F", "@me"], ["pr", "list", "--author=@mee"]):
            with self.assertRaises(ValueError, msg=bad):
                broker_tools.gh_argv(bad, gh="/gh")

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
                    ["api", "repos/o/r/pulls/%2e%2e/%2e%2e/%2e%2e/user/keys"], ["api", "repos/o/r/pulls%2Fx"],
                    ["api", "repos/o/r/branches/main/%70rotection"], ["api", "repos/o/r/pulls%5c"],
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
                     ["pr", "create", "--repo", "o/r", "--title", "t", "-bhello-w-e"],
                     ["pr", "create", "--repo", "o/r", "--title", "t", "--body", "-w https://example.com"],
                     ["pr", "view", "1", "-Ro/r"],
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

        async def runner(argv, cwd, timeout=None):
            seen.append((Path(argv[4]).read_text(), Path(argv[4]).resolve().is_relative_to(Path(cwd).resolve())))
            return 0, b"", False

        with mock.patch("sys.stderr"):
            result = asyncio.run(broker_tools.call("nexus_github", {"args": ["release", "upload", "v1", "app.tar"]},
                                                   ai="stella", home=str(home), runner=runner, admin=True))
        self.assertFalse(result["isError"])
        self.assertEqual(seen, [("tar", True)])

    def test_gh_run_disables_browser_and_editor_in_env(self):
        with tempfile.TemporaryDirectory() as cwd, mock.patch.dict(os.environ, {"BROWSER": "/usr/bin/open",
                                                                                 "EDITOR": "vi"}):
            code, out, truncated = asyncio.run(broker_tools.run(
                [sys.executable, "-c",
                 "import json, os; print(json.dumps({k: os.environ.get(k) for k in "
                 "('GH_BROWSER', 'BROWSER', 'GH_EDITOR', 'EDITOR', 'GH_PROMPT_DISABLED', 'NO_COLOR')}))"],
                cwd=cwd,
            ))
        self.assertEqual((code, truncated), (0, False))
        self.assertEqual(json.loads(out), {
            "GH_BROWSER": "false",
            "BROWSER": "/usr/bin/false",
            "GH_EDITOR": "false",
            "EDITOR": "/usr/bin/false",
            "GH_PROMPT_DISABLED": "1",
            "NO_COLOR": "1",
        })

    def test_ssh_runs_on_a_named_machine_and_copies_only_within_the_home(self):
        root = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, root)
        cwd = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, cwd)
        (root / ".git" / "hooks").mkdir(parents=True)
        (root / "out.txt").write_text("x")
        (root / "sub").mkdir()
        argv, finish = fleet_ssh_argv({"action": "run", "host": "hetzner2", "command": "uptime"}, root, cwd)
        self.assertEqual(argv[0], "/usr/bin/ssh")
        self.assertEqual(argv[-3:], ["--", "hetzner2", broker_tools.job_command("run", JOB, 150, "uptime")])
        self.assertIsNone(finish)
        argv, _ = fleet_ssh_argv({"action": "copy_to", "host": "mini-m5", "path": "out.txt", "remote": "/tmp/o"},
                                        root, cwd)
        self.assertEqual(argv[-1], "mini-m5:/tmp/o")
        self.assertEqual((Path(argv[-2]).name, Path(argv[-2]).read_text()), ("out.txt", "x"))
        self.assertTrue(Path(argv[-2]).is_relative_to(cwd))
        (root / "link").symlink_to("/etc/hosts")
        (root / "inside").symlink_to(root / "out.txt")
        argv, _ = fleet_ssh_argv({"action": "copy_to", "host": "h", "path": "inside", "remote": "/tmp"}, root, cwd)
        self.assertEqual(Path(argv[-2]).read_text(), "x")
        for bad in ({"action": "run", "host": "-oProxyCommand=sh", "command": "x"},
                    {"action": "copy_to", "host": "h", "path": "../escape", "remote": "/tmp"},
                    {"action": "copy_to", "host": "h", "path": "/etc/hosts", "remote": "/tmp"},
                    {"action": "copy_to", "host": "h", "path": "link", "remote": "/tmp"},
                    {"action": "copy_from", "host": "h", "path": ".git/hooks/pre-commit", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": ".GIT/hooks/pre-commit", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": ".mcp.json", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": ".MCP.JSON", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": ".claude/settings.json", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": ".CLAUDE/settings.json", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": "link", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": "..", "remote": "/x"},
                    {"action": "copy_from", "host": "h", "path": "sub/..", "remote": "/"},
                    {"action": "copy_from", "host": "h", "path": "sub/", "remote": "~"},
                    {"action": "copy_to", "host": "h", "path": "out.txt", "remote": "-oProxyCommand=x"}):
            with self.assertRaises(ValueError, msg=bad):
                fleet_ssh_argv(bad, root, cwd)

    def test_a_copy_lands_only_in_the_home_even_if_the_home_changes_under_it(self):
        root = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, root)
        outside = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, outside)
        home, cwd = root / "home", root / "cwd"
        home.mkdir()
        cwd.mkdir()
        (home / "sub").mkdir()
        argv, finish = fleet_ssh_argv({"action": "copy_from", "host": "h", "path": "sub/got.txt", "remote": "/r"},
                                             home, cwd)
        self.assertEqual(argv[-2:], ["h:/r", str(cwd / "incoming")])
        (cwd / "incoming").write_text("fetched")
        finish()
        self.assertEqual((home / "sub" / "got.txt").read_text(), "fetched")
        # The folder checked before the copy is swapped for a link out of the home before the file is written.
        argv, finish = fleet_ssh_argv({"action": "copy_from", "host": "h", "path": "sub/got.txt", "remote": "/r"},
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
            fleet_ssh_argv({"action": "copy_to", "host": "h", "path": "hard", "remote": "/r"}, home, cwd)
        argv, finish = fleet_ssh_argv({"action": "copy_from", "host": "h", "path": "hard", "remote": "/r"},
                                             home, cwd)
        with self.assertRaises(ValueError):
            finish()
        self.assertEqual((outside / "key").read_text(), "secret")

    def test_a_copy_from_goes_through_the_call_and_into_the_home(self):
        home = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, home)

        async def runner(argv, cwd, timeout=None):
            Path(argv[-1]).write_text("fetched")
            return 0, b"", False

        with mock.patch("sys.stderr"), mock.patch.object(broker_tools.registry_tool, "call", registry), \
                mock.patch.object(broker_tools, "this_machine", lambda host: False):
            result = asyncio.run(broker_tools.call("nexus_ssh", {"action": "copy_from", "host": "hetzner2",
                                                                 "path": "got.txt", "remote": "/r"},
                                                   ai="stella", home=str(home), registry=("/v",), runner=runner))
        self.assertFalse(result["isError"], result)
        self.assertEqual((home / "got.txt").read_text(), "fetched")

    def test_every_harness_with_ssh_reads_the_fleet_through_its_registry_binding(self):
        # nexus_ssh needs the conversation's registry binding (the vault the server sends with every driver's
        # "server" line, whatever the harness). Each harness kind that had nexus_ssh still gets the binding and
        # reaches a fleet machine; none that had no broker gains one.
        from nexus_rpc.backends import BACKENDS
        from nexus_rpc.driver import PROJECT_HARNESSES, broker_binding, project_enabled
        cwd = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, cwd)
        vault = ("/srv/bin/nexus-secrets", "/srv/vault/stella/work", str(cwd))
        seen = []

        def read(context, arguments):
            seen.append(context)
            return registry(context, arguments)

        async def runner(argv, folder, timeout=None):
            return 0, b"up", False

        self.assertEqual(set(BACKENDS), {"codex", "antigravity", "grok", "muse"})
        for harness in sorted(BACKENDS):
            for limit in (True, False):
                project = project_enabled(harness, limit, cwd, None)
                binding = broker_binding(harness, project, "stella", str(cwd), vault)
                had_ssh = harness == "codex" or (harness in PROJECT_HARNESSES and limit)
                self.assertEqual(binding is not None, had_ssh, msg=(harness, limit))
                if not binding:
                    continue
                seen.clear()
                with mock.patch("sys.stderr"), mock.patch.object(broker_tools.registry_tool, "call", read), \
                        mock.patch.object(broker_tools, "this_machine", lambda host: False):
                    result = asyncio.run(broker_tools.call(
                        "nexus_ssh", {"action": "run", "host": "hetzner2", "command": "uptime"}, runner=runner,
                        **binding))
                self.assertFalse(result["isError"], msg=(harness, limit, result))
                self.assertEqual(seen, [vault], msg=(harness, limit))

    def test_ssh_reaches_only_the_fleets_other_machines(self):
        root = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, root)
        for host in ("hetzner2", "HETZNER2", "hetzner2.tail1234.ts.net", "100.64.0.2", "hetzner2."):
            argv, _ = fleet_ssh_argv({"action": "run", "host": host, "command": "uptime"}, root, root)
            self.assertEqual(argv[-2:], [host, broker_tools.job_command("run", JOB, 150, "uptime")])
        for host in ("localhost", "127.0.0.1", "github.com", "evil.example", "hetzner2.evil.example", "studio",
                     "studio.tail1234.ts.net", "hetzner2.a.b.ts.net"):
            with self.assertRaises(ValueError, msg=host):
                fleet_ssh_argv({"action": "run", "host": host, "command": "uptime"}, root, root)

        async def runner(argv, cwd, timeout=None):
            raise AssertionError("ssh ran")

        with mock.patch("sys.stderr"):
            result = asyncio.run(broker_tools.call("nexus_ssh", {"action": "run", "host": "hetzner2", "command": "x"},
                                                   ai="stella", home=str(root), registry=None, runner=runner))
        self.assertTrue(result["isError"])
        self.assertIn("registry", result["content"][0]["text"])
        with mock.patch.object(broker_tools.registry_tool, "call", registry):
            self.assertEqual(broker_tools.fleet_machines(("/v",)), FLEET)
        with mock.patch.object(broker_tools.registry_tool, "call",
                               lambda context, arguments: {"isError": True, "content": [{"text": "no password"}]}):
            with self.assertRaises(ValueError):
                broker_tools.fleet_machines(("/v",))

    def test_a_field_nexus_ssh_does_not_take_is_named_with_the_ones_it_does(self):
        # Emma, 2026-12-02: localPath and remotePath (for path and remote) got a refusal that named neither.
        async def runner(argv, cwd, timeout=None):
            raise AssertionError("ssh ran")

        with tempfile.TemporaryDirectory() as root, mock.patch("sys.stderr"):
            result = asyncio.run(broker_tools.call("nexus_ssh", {"action": "copy_to", "host": "hetzner2",
                                                                 "localPath": "a", "remotePath": "/tmp/a"},
                                                   ai="stella", home=root, registry=None, runner=runner))
        self.assertTrue(result["isError"])
        text = result["content"][0]["text"]
        self.assertIn("localPath, remotePath", text)
        self.assertIn("path, remote", text)

    def test_this_machine_by_its_names_and_its_addresses(self):
        class Probe:
            local = ()

            def __init__(self, family, kind):
                pass

            def __enter__(self):
                return self

            def __exit__(self, *exc):
                return False

            def bind(self, address):
                if address[0] not in Probe.local:
                    raise OSError("not here")

        def ssh_says(hostname):
            return mock.patch.object(broker_tools.subprocess, "run", lambda *a, **k: subprocess.CompletedProcess(
                a, 0, stdout=f"user glenn\nhostname {hostname}\nport 22\n"))

        def resolves(address):
            return mock.patch.object(broker_tools.socket, "getaddrinfo",
                                     lambda *a, **k: [(socket.AF_INET, socket.SOCK_STREAM, 6, "", (address, 22))])

        with mock.patch.object(broker_tools.socket, "gethostname", lambda: "studio.local"), \
                mock.patch.object(broker_tools.socket, "socket", Probe):
            for alias, hostname, address, local, expected in (
                    ("hetzner2", "100.64.0.2", "100.64.0.2", (), False),
                    ("box", "localhost", "127.0.0.1", (), True),
                    ("box", "studio", "100.64.0.1", (), True),
                    ("studio.local", "studio.local", "100.64.0.1", (), True),
                    ("box", "box.example", "127.0.0.2", (), True),
                    ("box", "box.example", "0.0.0.0", (), True),
                    ("box", "box.example", "169.254.1.1", (), True),
                    ("box", "box.example", "100.64.0.1", ("100.64.0.1",), True)):
                with ssh_says(hostname), resolves(address):
                    Probe.local = local
                    self.assertEqual(broker_tools.this_machine(alias), expected, msg=(alias, hostname, address))

    def test_each_call_is_one_line_in_the_server_log(self):
        async def runner(argv, cwd, timeout=None):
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

        async def runner(argv, cwd, timeout=None):
            return 0, b"ok", False

        async def ssh(arguments, home, cwd, registry, tmp=()):
            return fleet_ssh_argv(arguments, home, cwd)

        calls = [("nexus_github", {"args": ["api", "repos/o/r/issues/1/comments?per_page=SECRET4", "-f",
                                            "body=SECRET1"]}),
                 ("nexus_github", {"args": ["pr", "create", "--repo", "o/r", "--title", "SECRET2", "--body", "x"]}),
                 ("nexus_github", {"args": ["status", "--org", "SECRET5"]}),
                 ("nexus_github", {"args": ["api", "repos/o/r/keys", "-H", "X: SECRET3"]}),
                 ("nexus_ssh", {"action": "run", "host": "hetzner2", "command": "echo SECRET6"}),
                 ("nexus_ssh", {"action": "run", "host": "SECRET7", "command": "echo x"})]
        with mock.patch("sys.stderr") as stderr:
            for name, arguments in calls:
                asyncio.run(broker_tools.call(name, arguments, ai="stella", home=str(home), runner=runner, ssh=ssh,
                                              admin=True))
        lines = "".join(c.args[0] for c in stderr.write.call_args_list)
        self.assertNotIn("SECRET", lines)
        for line in ("tool=nexus_github target=github.com command=api POST repos/o/r/issues/1/comments result=exit 0",
                     "tool=nexus_github target=github.com command=pr create result=exit 0",
                     "tool=nexus_github target=github.com command=status result=exit 0",
                     "tool=nexus_github target=- command=- result=refused",
                     "tool=nexus_ssh target=hetzner2 command=run result=exit 0",
                     "tool=nexus_ssh target=- command=- result=refused"):
            self.assertIn(line, lines)


class SshCopyPlaces(unittest.TestCase):
    """nexus_ssh copies read from and land in the AI's work directory or its tmp, at the path given, and nowhere else
    (Aurora and Johnny, 2026-11-30: copy_from landed in the project root, copy_to refused a file in tmp)."""

    def setUp(self):
        self.root = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, self.root)
        self.home, self.tmp, self.other, self.cwd = (self.root / n for n in ("work", "tmp", "other", "cwd"))
        for folder in (self.home / "sub", self.tmp / "deep", self.tmp / ".git", self.other, self.cwd):
            folder.mkdir(parents=True)

    def fetch(self, path, remote="/srv/data/report.txt"):
        """A copy_from of `remote` to `path`, the fetched bytes put where scp puts them, then finish; where it landed."""
        argv, finish = fleet_ssh_argv({"action": "copy_from", "host": "h", "path": path, "remote": remote},
                                      self.home, self.cwd, tmp=(self.tmp,))
        self.assertEqual(argv[-2], f"h:{remote}")
        Path(argv[-1]).write_text(f"fetched {path}")
        finish()
        return Path(argv[-1])

    def test_copy_from_lands_at_the_destination_given(self):
        for path, landed in (("got.txt", self.home / "got.txt"),
                             ("sub/got.txt", self.home / "sub" / "got.txt"),
                             (str(self.home / "sub" / "abs.txt"), self.home / "sub" / "abs.txt"),
                             (str(self.tmp / "t.txt"), self.tmp / "t.txt"),
                             (str(self.tmp / "deep" / "t.txt"), self.tmp / "deep" / "t.txt"),
                             ("sub/", self.home / "sub" / "report.txt"),
                             ("sub", self.home / "sub" / "report.txt"),
                             (str(self.tmp / "deep"), self.tmp / "deep" / "report.txt")):
            with self.subTest(path=path):
                self.fetch(path)
                self.assertEqual(landed.read_text(), f"fetched {path}")
        self.assertEqual(sorted(p.name for p in self.home.iterdir()), ["got.txt", "sub"])
        self.assertEqual(list(self.other.iterdir()), [])

    def test_copy_from_refuses_a_destination_outside_the_work_directory_and_tmp(self):
        (self.home / "out").symlink_to(self.other)
        for path in (str(self.other / "x.txt"), "../other/x.txt", "out/x.txt", str(self.tmp / ".git" / "x"),
                     str(self.tmp / ".git"), "/etc/x.txt"):
            with self.subTest(path=path), self.assertRaises(ValueError) as caught:
                fleet_ssh_argv({"action": "copy_from", "host": "h", "path": path, "remote": "/r/x.txt"},
                               self.home, self.cwd, tmp=(self.tmp,))
            if path != "/etc/x.txt":
                self.assertIn(f"must be in your work directory ({self.home}) or {self.tmp}", str(caught.exception))
        # A folder to be made is checked as the file is: inside, outside a .git, never under a link (nothing is made).
        for path in ("../other/new/x.txt", "out/new/x.txt", str(self.tmp / ".git" / "new" / "x"),
                     "new/.git/x.txt", "new/.GIT/hooks/x", str(self.other / "new" / "x.txt")):
            with self.subTest(path=path), self.assertRaises(ValueError) as caught:
                fleet_ssh_argv({"action": "copy_from", "host": "h", "path": path, "remote": "/r/x.txt"},
                               self.home, self.cwd, tmp=(self.tmp,))
            self.assertIn(f"must be in your work directory ({self.home}) or {self.tmp}", str(caught.exception))
        self.assertFalse((self.home / "new").exists())
        # Without the tmp places, tmp is outside as everything else is.
        with self.assertRaises(ValueError):
            fleet_ssh_argv({"action": "copy_from", "host": "h", "path": str(self.tmp / "t.txt"), "remote": "/r"},
                           self.home, self.cwd)
        self.assertEqual(list(self.other.iterdir()), [])

    def test_copy_from_makes_the_folders_it_lands_in(self):
        # Aurora, 2026-12-08: a copy "refuses when the destination folder doesn't exist". The folders are made at the
        # write, inside the work directory or tmp, and the check before the copy makes none.
        for path, landed in (("new/deeper/got.txt", self.home / "new/deeper/got.txt"),
                             ("made/", self.home / "made/report.txt"),
                             (str(self.tmp / "t1/t2/t.txt"), self.tmp / "t1/t2/t.txt"),
                             (str(self.home / "sub/x/y.txt"), self.home / "sub/x/y.txt")):
            with self.subTest(path=path):
                argv, finish = fleet_ssh_argv({"action": "copy_from", "host": "h", "path": path,
                                               "remote": "/srv/data/report.txt"}, self.home, self.cwd, tmp=(self.tmp,))
                self.assertFalse(landed.parent.exists())
                Path(argv[-1]).write_text(f"fetched {path}")
                finish()
                self.assertEqual(landed.read_text(), f"fetched {path}")
        # A folder swapped for a link between the check and the write is not followed.
        argv, finish = fleet_ssh_argv({"action": "copy_from", "host": "h", "path": "swap/inner/x.txt", "remote": "/r"},
                                      self.home, self.cwd, tmp=(self.tmp,))
        (self.home / "swap").symlink_to(self.other)
        Path(argv[-1]).write_text("never")
        with self.assertRaises(ValueError):
            finish()
        # A file where a folder would go: refused before the copy runs.
        (self.home / "plain").write_text("")
        with self.assertRaises(ValueError) as caught:
            fleet_ssh_argv({"action": "copy_from", "host": "h", "path": "plain/x/y.txt", "remote": "/r"},
                           self.home, self.cwd, tmp=(self.tmp,))
        self.assertIn("cannot be made", str(caught.exception))
        self.assertEqual(list(self.other.iterdir()), [])

    def test_copy_to_sends_the_files_mode(self):
        # Johnny, 2026-12-08: copy_to landed a file mode 0600. scp makes the remote file with the sent file's mode, so
        # the copy staged for it keeps the source's, never setuid, setgid or sticky. The driver's umask is 077.
        self.addCleanup(os.umask, os.umask(0o077))
        for mode, sent in ((0o644, 0o644), (0o600, 0o600), (0o755, 0o755), (0o4755, 0o755), (0o2750, 0o750)):
            with self.subTest(mode=oct(mode)):
                source = self.home / f"m{mode:o}"
                source.write_text("x")
                source.chmod(mode)
                argv, _ = fleet_ssh_argv({"action": "copy_to", "host": "h", "path": source.name, "remote": "/r/x"},
                                         self.home, self.cwd, tmp=(self.tmp,))
                self.assertEqual(os.stat(argv[-2]).st_mode & 0o7777, sent)

    def test_copy_to_sends_a_file_from_the_work_directory_or_tmp_only(self):
        (self.tmp / "deep" / "built.bin").write_text("tmp file")
        (self.home / "notes.txt").write_text("work file")
        (self.other / "key").write_text("secret")
        for path, sent in ((str(self.tmp / "deep" / "built.bin"), "tmp file"), ("notes.txt", "work file"),
                           (str(self.home / "notes.txt"), "work file")):
            argv, _ = fleet_ssh_argv({"action": "copy_to", "host": "h", "path": path, "remote": "/r/x"},
                                     self.home, self.cwd, tmp=(self.tmp,))
            self.assertEqual(Path(argv[-2]).read_text(), sent)
            self.assertTrue(Path(argv[-2]).is_relative_to(self.cwd))
        for path in (str(self.other / "key"), "../other/key"):
            with self.subTest(path=path), self.assertRaises(ValueError) as caught:
                fleet_ssh_argv({"action": "copy_to", "host": "h", "path": path, "remote": "/r/x"},
                               self.home, self.cwd, tmp=(self.tmp,))
            self.assertIn("must be in your work directory", str(caught.exception))

    def test_the_remote_folder_a_copy_to_makes(self):
        for remote, folder in (("/srv/a/b/f.txt", "/srv/a/b"), ("~/drop/f.txt", "drop"), ("drop/f", "drop"),
                               ("/srv/a/", "/srv/a"), ("f.txt", None), ("/f.txt", None), ("~/f.txt", None),
                               ("/srv/it's here/f", "/srv/it's here")):
            self.assertEqual(broker_tools.remote_folder(remote), folder, remote)
        self.assertEqual(broker_tools.mkdir_argv("h", "/srv/it's here/f")[-3:],
                         ["--", "h", "mkdir -p -- '/srv/it'\"'\"'s here'"])
        self.assertIsNone(broker_tools.mkdir_argv("h", "f.txt"))

    def call(self, arguments, answers):
        """broker_tools.call for nexus_ssh with a runner that answers each argv in turn; the argvs it was given."""
        seen = []

        async def runner(argv, cwd, timeout=None):
            seen.append(argv)
            return answers[len(seen) - 1]

        async def ssh(arguments, home, cwd, registry, tmp=()):
            return fleet_ssh_argv(arguments, home, cwd, tmp)

        with mock.patch("sys.stderr"):
            result = asyncio.run(broker_tools.call("nexus_ssh", arguments, ai="stella", home=str(self.home),
                                                   tmp=(self.tmp,), runner=runner, ssh=ssh))
        return result, seen

    def test_copy_to_makes_a_missing_remote_folder_then_copies(self):
        (self.tmp / "f.txt").write_text("x")
        missing = (1, b'scp: dest open "/srv/new/f.txt": No such file or directory\n', False)
        result, seen = self.call({"action": "copy_to", "host": "h", "path": str(self.tmp / "f.txt"),
                                  "remote": "/srv/new/f.txt"}, [missing, (0, b"", False), (0, b"", False)])
        self.assertFalse(result["isError"], result)
        self.assertEqual([a[0] for a in seen], ["/usr/bin/scp", "/usr/bin/ssh", "/usr/bin/scp"])
        self.assertEqual(seen[1][-3:], ["--", "h", "mkdir -p -- /srv/new"])
        self.assertEqual(seen[0], seen[2])

    def test_copy_to_says_plainly_when_the_remote_folder_cannot_be_made(self):
        (self.home / "f.txt").write_text("x")
        missing = (1, b"scp: /srv/locked/f.txt: No such file or directory\n", False)
        result, seen = self.call({"action": "copy_to", "host": "h", "path": "f.txt", "remote": "/srv/locked/f.txt"},
                                 [missing, (1, b"mkdir: /srv/locked: Permission denied\n", False)])
        self.assertTrue(result["isError"])
        self.assertEqual(result["content"][0]["text"],
                         "The folder for /srv/locked/f.txt does not exist on h and could not be made: "
                         "mkdir: /srv/locked: Permission denied")
        self.assertEqual(len(seen), 2)
        # Any other failure is scp's own, with nothing made.
        result, seen = self.call({"action": "copy_to", "host": "h", "path": "f.txt", "remote": "/srv/f.txt"},
                                 [(1, b"scp: Connection refused\n", False)])
        self.assertTrue(result["isError"])
        self.assertEqual(len(seen), 1)

    def test_copy_from_through_the_call_lands_in_tmp(self):
        async def runner(argv, cwd, timeout=None):
            Path(argv[-1]).write_text("fetched")
            return 0, b"", False

        async def ssh(arguments, home, cwd, registry, tmp=()):
            return fleet_ssh_argv(arguments, home, cwd, tmp)

        with mock.patch("sys.stderr"):
            result = asyncio.run(broker_tools.call("nexus_ssh", {"action": "copy_from", "host": "h", "remote": "/r/a.txt",
                                                                 "path": str(self.tmp) + "/"},
                                                   ai="stella", home=str(self.home), tmp=(self.tmp,), runner=runner,
                                                   ssh=ssh))
        self.assertFalse(result["isError"], result)
        self.assertEqual((self.tmp / "a.txt").read_text(), "fetched")
        self.assertFalse((self.home / "a.txt").exists())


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
                             ["fetch", "-q", "https://github.com/o/r", "main"],
                             ["fetch", "-q", "github.com:o/r.git", "main"],
                             ["fetch", "-q", "ssh://github.com/o/r", "main"]):
                    proc = await asyncio.create_subprocess_exec(*git, *args, env=env, stderr=asyncio.subprocess.PIPE)
                    _, err = await asyncio.wait_for(proc.communicate(), 30)
                    self.assertEqual(proc.returncode, 0, err)
                directory = grant.directory
            # The AI's directory stays for its next turn, with the helper; the sockets go with the grant.
            self.assertEqual(directory, root.resolve() / f"nexus-git-{os.getuid()}-t")
            self.assertEqual(sorted(p.name for p in directory.iterdir()), ["git-connect"])

        asyncio.run(run())
        head = subprocess.run(["git", "-C", str(bare), "rev-parse", "main"], capture_output=True, text=True).stdout
        self.assertEqual(head, subprocess.run([*git, "rev-parse", "main"], capture_output=True, text=True).stdout)
        self.assertEqual([a[-1].split()[0] for a in seen], ["git-receive-pack"] + ["git-upload-pack"] * 3)


    @unittest.skipUnless(shutil.which("git") and Path("/usr/bin/nc").exists(), "requires git and /usr/bin/nc")
    def test_push_through_extra_routes_reaches_exactly_the_listed_repositories(self):
        # The home's route and an extra route on the same host: a local bare repository per repository stands in for
        # the host. The AI's own git pushes its home, a listed repository and one of the listed owner's, each to its
        # own; a repository no route lists, another owner and a look-alike owner are refused before any ssh.
        root = Path(tempfile.mkdtemp(dir="/private/tmp" if sys.platform == "darwin" else None))
        self.addCleanup(shutil.rmtree, root)
        names = ("mas-bandwidth/rowan", "mas-bandwidth/ideas", "robotgamedevelopers/nexus")
        bares = {}
        for name in names:
            bares[name] = root / (name.replace("/", "_") + ".git")
            subprocess.run(["git", "init", "-q", "--bare", str(bares[name])], check=True)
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
            name = repository.strip("'").removesuffix(".git")
            return await asyncio.create_subprocess_exec(service, str(bares[name]), stdin=asyncio.subprocess.PIPE,
                                                        stdout=asyncio.subprocess.PIPE)

        async def run():
            routes = parse_routes([MAS_ROUTE, MAS_EXTRA])
            refusals = []
            with mock.patch("sys.stderr", io.StringIO()):
                async with GitGrant("github-rowan", ai="t", spawn=spawn, base=str(root), route=routes) as grant:
                    env = {**os.environ, **grant.env, "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_SSH_COMMAND": "/usr/bin/false",
                           "GIT_TERMINAL_PROMPT": "0"}
                    for url in (f"git@{MAS}:mas-bandwidth/rowan.git", f"git@{MAS}:mas-bandwidth/ideas.git",
                                f"ssh://git@{MAS}/robotgamedevelopers/nexus"):
                        proc = await asyncio.create_subprocess_exec(*git, "push", "-q", url, "main", env=env,
                                                                    stderr=asyncio.subprocess.PIPE)
                        _, err = await asyncio.wait_for(proc.communicate(), 30)
                        self.assertEqual(proc.returncode, 0, err)
                    for url in (f"git@{MAS}:mas-bandwidth/other.git", f"git@{MAS}:robotgamedevelopers-evil/nexus.git",
                                f"git@{MAS}:Robotgamedevelopers/nexus.git", f"git@{MAS}:team/tool.kit.git"):
                        proc = await asyncio.create_subprocess_exec(*git, "push", "-q", url, "main", env=env,
                                                                    stderr=asyncio.subprocess.PIPE)
                        _, err = await asyncio.wait_for(proc.communicate(), 30)
                        self.assertNotEqual(proc.returncode, 0, url)
                        refusals.append(err)
            return refusals

        refusals = asyncio.run(run())
        for err in refusals:
            self.assertIn(b"remote error: nexus: refused: Not a repository this AI's routes reach on that git host.", err)
        head = subprocess.run([*git, "rev-parse", "main"], capture_output=True, text=True).stdout
        for name in names:
            self.assertEqual(subprocess.run(["git", "-C", str(bares[name]), "rev-parse", "main"], capture_output=True,
                                            text=True).stdout, head, name)
        self.assertEqual([argv[-1] for argv in seen], ["git-receive-pack 'mas-bandwidth/rowan.git'",
                                                      "git-receive-pack 'mas-bandwidth/ideas.git'",
                                                      "git-receive-pack 'robotgamedevelopers/nexus.git'"])
        for argv in seen:
            self.assertEqual(argv[6:11], [f"-oHostname={MAS}", f"-oHostKeyAlias={MAS}", "-p", "22", "git@git-mas-rowan"])

    @unittest.skipUnless(shutil.which("git") and Path("/usr/bin/nc").exists(), "requires git and /usr/bin/nc")
    def test_push_and_fetch_to_a_second_git_host_through_the_grant(self):
        # The same grant, with a route: two local bare repositories stand in for github.com and for the second host,
        # and each URL reaches its own, on its own ssh; a host the driver was not given reaches nothing.
        root = Path(tempfile.mkdtemp(dir="/private/tmp" if sys.platform == "darwin" else None))
        self.addCleanup(shutil.rmtree, root)
        bares = {}
        for name in ("github", "mas"):
            bares[name] = root / f"{name}.git"
            subprocess.run(["git", "init", "-q", "--bare", str(bares[name])], check=True)
        work = root / "work"
        subprocess.run(["git", "init", "-q", "-b", "main", str(work)], check=True)
        (work / "a").write_text("a\n")
        git = ["git", "-C", str(work), "-c", "user.name=T", "-c", "user.email=t@example.invalid"]
        subprocess.run([*git, "add", "a"], check=True)
        subprocess.run([*git, "commit", "-qm", "a"], check=True)
        seen = []

        async def spawn(argv):
            seen.append(argv)
            service, _ = argv[-1].split()
            there = "mas" if f"-oHostname={MAS}" in argv else "github"
            return await asyncio.create_subprocess_exec(service, str(bares[there]), stdin=asyncio.subprocess.PIPE,
                                                        stdout=asyncio.subprocess.PIPE)

        async def run():
            route = parse_route(MAS_ROUTE)
            logged = io.StringIO()
            with mock.patch("sys.stderr", logged):
                async with GitGrant("github-rowan", ai="t", spawn=spawn, base=str(root), route=route) as grant:
                    env = {**os.environ, **grant.env, "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_SSH_COMMAND": "/usr/bin/false",
                           "GIT_TERMINAL_PROMPT": "0"}
                    for args in (["push", "-q", f"git@{MAS}:mas-bandwidth/rowan.git", "main"],
                                 ["fetch", "-q", f"ssh://git@{MAS}/mas-bandwidth/rowan", "main"],
                                 ["fetch", "-q", f"{MAS}:mas-bandwidth/rowan.git", "main"],
                                 ["fetch", "-q", f"ssh://git@{MAS}:22/mas-bandwidth/rowan.git", "main"]):
                        proc = await asyncio.create_subprocess_exec(*git, *args, env=env, stderr=asyncio.subprocess.PIPE)
                        _, err = await asyncio.wait_for(proc.communicate(), 30)
                        self.assertEqual(proc.returncode, 0, err)
                    mas_calls = len(seen)
                    # github.com is not there yet: nothing was pushed to it. A push to it goes to its own ssh.
                    proc = await asyncio.create_subprocess_exec(*git, "push", "-q", "git@github.com:o/r.git", "main",
                                                                env=env, stderr=asyncio.subprocess.PIPE)
                    _, err = await asyncio.wait_for(proc.communicate(), 30)
                    self.assertEqual(proc.returncode, 0, err)
                    # A host the driver was given no route for, named on the grant's socket as the rewrite would name
                    # it, or another repository on the routed host: the driver answers one Git error packet and closes
                    # the connection before any ssh, whatever it names.
                    before = len(seen)
                    for asked, why in (("@git.example.net/mas-bandwidth/rowan.git", "Unknown git host."),
                                       ("@github.com/o/r.git", "Unknown git host."),
                                       (f"@{MAS}/mas-bandwidth/other.git", "Not this AI's home on that git host.")):
                        reader, writer = await asyncio.open_unix_connection(str(grant.sockets[0]))
                        writer.write(asked.encode() + b"\n0000")
                        await writer.drain()
                        self.assertEqual(await asyncio.wait_for(reader.read(), 10),
                                         git_error("refused: " + why))
                        writer.close()
                    self.assertEqual(len(seen), before)
                    # The AI's own git, refused the same way through git-connect, ends with the host's error and does
                    # not wait (Johnny, 2026-12-10): before the error packet it waited for ever on nc.
                    proc = await asyncio.create_subprocess_exec(*git, "fetch", "-q",
                                                                f"git@{MAS}:mas-bandwidth/other.git", "main", env=env,
                                                                stderr=asyncio.subprocess.PIPE)
                    _, err = await asyncio.wait_for(proc.communicate(), 30)
                    self.assertNotEqual(proc.returncode, 0)
                    self.assertIn(b"remote error: nexus: refused: Not this AI's home on that git host.", err)
            return mas_calls, logged.getvalue()

        mas_calls, logged = asyncio.run(run())
        head = subprocess.run([*git, "rev-parse", "main"], capture_output=True, text=True).stdout
        for name in ("github", "mas"):
            self.assertEqual(subprocess.run(["git", "-C", str(bares[name]), "rev-parse", "main"], capture_output=True,
                                            text=True).stdout, head)
        self.assertEqual(mas_calls, 4)
        for argv in seen[:4]:
            self.assertEqual(argv[6:10], [f"-oHostname={MAS}", f"-oHostKeyAlias={MAS}", "-p", "22"])
            self.assertEqual(argv[10], "git@git-mas-rowan")
        self.assertEqual(seen[4][6:10], ["-oHostname=github.com", "-p", "22", "git@github-rowan"])
        # One line per connection, naming the host reached; a refused host is not echoed.
        self.assertIn(f"target={MAS}/mas-bandwidth/rowan command=git-receive-pack result=exit 0", logged)
        self.assertIn("target=github.com/o/r command=git-receive-pack result=exit 0", logged)
        self.assertIn("target=?/? command=git-upload-pack result=refused", logged)
        self.assertEqual(logged.count("target=?/? command=git-upload-pack result=refused"), 4)
        self.assertNotIn("git.example.net", logged)

    @unittest.skipUnless(shutil.which("git") and Path("/usr/bin/nc").exists(), "requires git and /usr/bin/nc")
    def test_a_remote_kept_from_a_turn_that_did_not_hold_the_directory_fetches_the_next_turn(self):
        # Johnny, 2026-12-02: a remote set to the URL a turn's git used failed the next turn ("No such file or
        # directory" on git-connect) when that turn had served from a fresh directory.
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

        async def spawn(argv):
            service, _ = argv[-1].split()
            return await asyncio.create_subprocess_exec(service, str(bare), stdin=asyncio.subprocess.PIPE,
                                                        stdout=asyncio.subprocess.PIPE)

        async def call(grant, *args):
            env = {**os.environ, **grant.env, "GIT_CONFIG_GLOBAL": "/dev/null"}
            proc = await asyncio.create_subprocess_exec(*git, *args, env=env, stderr=asyncio.subprocess.PIPE)
            _, err = await asyncio.wait_for(proc.communicate(), 30)
            return proc.returncode, err

        async def run():
            async with GitGrant("github.com", ai="t", spawn=spawn, base=str(root)):
                async with GitGrant("github.com", ai="t", spawn=spawn, base=str(root)) as second:
                    # The URL this turn's git used, kept in the remote by hand, as Johnny did.
                    key = next(second.env[k] for k in second.env if second.env[k].startswith("url.ext::"))
                    url = key[len("url."):-len(".insteadOf")] + "o/r.git"
                    self.assertEqual(await call(second, "remote", "add", "origin", url), (0, b""))
                    code, err = await call(second, "push", "-q", "origin", "main")
                    self.assertEqual(code, 0, err)
            async with GitGrant("github.com", ai="t", spawn=spawn, base=str(root)) as later:
                code, err = await call(later, "fetch", "-q", "origin", "main")
                self.assertEqual(code, 0, err)

        asyncio.run(run())


class GrantDirectory(unittest.TestCase):
    """An ext:: URL naming the git-connect helper, kept in a remote, failed the next turn ("No such file"): each turn's
    grant had a fresh directory. An AI's grant directory is now the same every turn and across driver restarts."""

    def setUp(self):
        self.base = Path(tempfile.mkdtemp(dir="/private/tmp" if sys.platform == "darwin" else None)).resolve()
        self.addCleanup(shutil.rmtree, self.base)

    def open(self, grant):
        async def run():
            async with grant:
                return grant.directory, grant.sockets, all(p.exists() for p in grant.sockets)
        return asyncio.run(run())

    def test_the_same_directory_every_turn(self):
        first, _, served = self.open(GitGrant(ai="johnny", base=str(self.base)))
        second, sockets, _ = self.open(GitGrant(ai="johnny", base=str(self.base)))
        self.assertTrue(served)
        self.assertEqual(first, self.base / f"nexus-git-{os.getuid()}-johnny")
        self.assertEqual(second, first)
        self.assertTrue((first / "git-connect").is_file())
        self.assertFalse(any(p.exists() for p in sockets))
        self.assertEqual(first.stat().st_mode & 0o777, 0o700)
        # Another AI has its own.
        other, _, _ = self.open(GitGrant(ai="stella", base=str(self.base)))
        self.assertNotEqual(other, first)

    def test_a_url_from_any_turn_names_a_helper_that_stays(self):
        """Johnny, 2026-12-02: "The first fetch died with 'No such file or directory' on git-connect and 'fatal: Could
        not read from remote repository,' and I had to point the remote at the new helper by hand." A turn that could
        not hold the AI's own directory (another driver of the same AI held it, or the AI had no name) served from a
        fresh directory and named it in its URL; the directory went with the turn, and a remote kept with that URL
        broke. Every URL now names the login's own helper, which stays; the helper finds the turn's sockets through
        NEXUS_GIT_GRANT."""
        def helper(env):
            # url.ext::/bin/sh <helper> <directory> %S .insteadOf
            return Path(env["GIT_CONFIG_KEY_1"].split()[1])

        async def run():
            kept = []
            async with GitGrant(ai="johnny", base=str(self.base)) as held:
                kept.append((held.env, held.directory))
                async with GitGrant(ai="johnny", base=str(self.base)) as second:
                    kept.append((second.env, second.directory))
            async with GitGrant(ai="", base=str(self.base)) as nameless:
                kept.append((nameless.env, nameless.directory))
            return kept
        kept = asyncio.run(run())
        self.open(GitGrant(ai="johnny", base=str(self.base)))
        for env, directory in kept:
            self.assertTrue(helper(env).is_file(), helper(env))
            self.assertEqual(helper(env), self.base / f"nexus-git-{os.getuid()}" / "git-connect")
            self.assertEqual(env.get("NEXUS_GIT_GRANT"), str(directory))
        # The login's helper directory is its own, mode 0700, and holds the helper alone.
        shared = self.base / f"nexus-git-{os.getuid()}"
        self.assertEqual(shared.stat().st_mode & 0o777, 0o700)
        self.assertEqual(sorted(p.name for p in shared.iterdir()), ["git-connect"])


    def test_a_link_the_sandbox_left_is_replaced_never_written_through(self):
        directory, _, _ = self.open(GitGrant(ai="johnny", base=str(self.base)))
        target = self.base / "outside"
        target.write_text("kept\n")
        (directory / "git-connect").unlink()
        (directory / "git-connect").symlink_to(target)
        (directory / "git-upload-pack").symlink_to(target)
        _, _, served = self.open(GitGrant(ai="johnny", base=str(self.base)))
        self.assertTrue(served)
        self.assertEqual(target.read_text(), "kept\n")
        self.assertFalse((directory / "git-connect").is_symlink())

    def test_a_directory_not_held_serves_one_turn_alone(self):
        async def run():
            async with GitGrant(ai="johnny", base=str(self.base)) as held:
                # A second driver of the same AI while the first holds it: a fresh directory, gone after.
                async with GitGrant(ai="johnny", base=str(self.base)) as second:
                    self.assertNotEqual(second.directory, held.directory)
                    fresh = second.directory
                self.assertFalse(fresh.exists())
        asyncio.run(run())
        for ai in ("", "../x", "Johnny"):
            directory, _, _ = self.open(GitGrant(ai=ai, base=str(self.base)))
            self.assertFalse(directory.exists(), ai)
        # Something in its place that is not this login's private directory (here, open to others): never used.
        stable = self.base / f"nexus-git-{os.getuid()}-emma"
        stable.mkdir()
        stable.chmod(0o755)
        directory, _, _ = self.open(GitGrant(ai="emma", base=str(self.base)))
        self.assertNotEqual(directory, stable)


class AIsOwn(unittest.TestCase):
    """nexus_ssh and nexus_github for an AI other than the admin (owner, 2026-12-11: "No other AIs should be able to get
    root."): ssh as the AI's own login with its own key through nexus-secrets ai-ssh, never the person's ssh setup; gh
    with no workflow started, nothing under .github/, and writes only in a granted repository."""

    CASES = json.loads((Path(__file__).resolve().parents[2] / "tests/driver/ai_ssh_cases.json").read_text())

    def server(self, grants="", mode=0o600):
        root = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, root)
        (root / "vault" / "stella").mkdir(parents=True)
        if grants is not None:
            (root / "tool-grants").write_text(grants)
            os.chmod(root / "tool-grants", mode)
        return root, ("/srv/bin/nexus-secrets", str(root / "vault" / "stella" / "work"))

    def test_the_ais_own_client_call_is_the_cases(self):
        run, copy = self.CASES["run"], self.CASES["copy"]
        system = lambda path: False
        argv = broker_tools.own_argv(
            ["/usr/bin/ssh", *broker_tools.SSH_OPTIONS, "--", run["host"], "uptime"], run["ai"], run["host"],
            run["address"], run["helper"], client=lambda p: broker_tools.own_client(p, system))
        self.assertEqual(argv, run["argv"])
        argv = broker_tools.own_argv(
            ["/usr/bin/scp", "-q", *broker_tools.SSH_OPTIONS, "--", "/tmp/call/f.txt", f"{copy['host']}:out/f.txt"],
            copy["ai"], copy["host"], copy["address"], copy["helper"], client=lambda p: broker_tools.own_client(p, system))
        self.assertEqual(argv, copy["argv"])
        mkdir = broker_tools.own_mkdir_argv(argv, "out/f.txt")
        self.assertEqual(mkdir[:4], argv[:4])
        self.assertEqual(mkdir[-3:], ["--", copy["address"], "mkdir -p -- out"])
        self.assertNotIn("-q", mkdir)

    def test_the_ais_own_call_never_carries_the_persons_settings(self):
        argv = broker_tools.own_argv(
            ["/usr/bin/ssh", *broker_tools.SSH_OPTIONS, "-T", "-oStrictHostKeyChecking=no", "-oControlPath=/x",
             "--", "hetzner2", "x"], "stella", "hetzner2", "hetzner2.t.ts.net", "/h")
        self.assertEqual(argv[5:8], ["-F", "/dev/null", "-oUser=stella"])
        self.assertNotIn("-oStrictHostKeyChecking=no", argv)
        self.assertNotIn("-oControlPath=/x", argv)
        self.assertEqual(argv.count("-oControlPath=none"), 1)
        for bad in ("Stella", "glenn-x", "", "../a"):
            with self.assertRaises(ValueError, msg=bad):
                broker_tools.own_argv(["/usr/bin/ssh", "--", "h", "x"], bad, "h", "h", "/h")
        with self.assertRaises(ValueError):
            broker_tools.own_argv(["/usr/bin/ssh", "--", "h", "x"], "stella", "h", "h", None)

    def test_ssh_for_an_ai_is_its_own_login_and_for_the_admin_as_before(self):
        root = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, root)
        machines = [("hetzner2", "hetzner2.t.ts.net"), ("studio", "studio.t.ts.net")]
        arguments = {"action": "run", "host": "hetzner2", "command": "uptime", "job": JOB}
        with mock.patch.object(broker_tools, "fleet_machines", lambda registry: machines), \
                mock.patch.object(broker_tools, "this_machine", lambda host: False):
            own, _ = asyncio.run(broker_tools.ssh_checked(arguments, str(root), str(root), ("/h", "/s/vault/a/b"),
                                                          own="stella"))
            admin, _ = asyncio.run(broker_tools.ssh_checked(arguments, str(root), str(root), ("/h", "/s/vault/a/b")))
        self.assertEqual(own[:4], ["/h", "ai-ssh", "stella", "--"])
        self.assertEqual(own[own.index("--", 5) + 1], "hetzner2.t.ts.net")
        self.assertEqual(admin[0], "/usr/bin/ssh")
        self.assertNotIn("-F", admin)

    def test_an_ais_ssh_refusals_are_said_and_never_fall_back(self):
        root = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, root)
        machines = [("hetzner2", "hetzner2.t.ts.net")]
        for output, words in ((b"stella@h: Permission denied (publickey).\n", "has no login for stella"),
                              (b"Host key verification failed.\r\n", "host key is not the one"),
                              (b'Load key "/k": unknown or unsupported key type\nPermission denied (publickey).',
                               "cannot read its type"),
                              (b"nexus-ai-ssh: stella has no key of its own\n", "has no key of its own")):
            seen = []

            async def runner(argv, cwd, timeout=None, stdin=None, output=output):
                seen.append(argv)
                return 255, output, False

            with mock.patch("sys.stderr"), mock.patch.object(broker_tools, "fleet_machines", lambda r: machines), \
                    mock.patch.object(broker_tools, "this_machine", lambda host: False):
                result = asyncio.run(broker_tools.call("nexus_ssh", {"action": "run", "host": "hetzner2",
                                                                     "command": "id"}, ai="stella", home=str(root),
                                                       registry=("/h", "/s/vault/stella/w"), runner=runner,
                                                       job=lambda: JOB))
            self.assertTrue(result["isError"])
            self.assertIn(words, result["content"][0]["text"])
            self.assertEqual(len(seen), 1)
            self.assertEqual(seen[0][1], "ai-ssh")

    def test_gh_for_an_ai_starts_no_workflow_and_writes_only_where_granted(self):
        root, registry = self.server("stella github.repo.robotgamedevelopers.inky\n")
        server = str(root)
        allowed = [["pr", "list", "--repo", "o/r"], ["run", "view", "1", "-R", "o/r"], ["api", "repos/o/r/pulls"],
                   ["api", "graphql", "-f", "query={ viewer { login } }"], ["search", "prs", "x"],
                   ["pr", "create", "--repo", "robotgamedevelopers/inky", "--title", "t", "--body", "b"],
                   ["api", "-X", "POST", "repos/robotgamedevelopers/inky/issues", "-f", "title=t"],
                   ["api", "-X", "PUT", "repos/robotgamedevelopers/inky/contents/src/a.c", "-f", "message=m"],
                   ["run", "cancel", "5", "--repo", "robotgamedevelopers/inky"]]
        for args in allowed:
            broker_tools.gh_argv(args, gh="/gh")
            broker_tools.gh_for_ai(args, "stella", server)
        refused = {
            "admin's alone": [["workflow", "run", "ci.yml", "--repo", "robotgamedevelopers/inky"],
                              ["workflow", "enable", "ci", "-R", "robotgamedevelopers/inky"],
                              ["run", "rerun", "5", "--repo", "robotgamedevelopers/inky"],
                              ["api", "-X", "POST", "repos/robotgamedevelopers/inky/actions/workflows/ci.yml/dispatches",
                               "-f", "ref=main"],
                              ["api", "-X", "POST", "repos/robotgamedevelopers/inky/actions/runs/5/rerun"],
                              ["api", "-X", "PUT", "repos/robotgamedevelopers/inky/contents/.github/workflows/x.yml",
                               "-f", "message=m"],
                              ["api", "-X", "POST", "repos/robotgamedevelopers/inky/git/trees", "-f", "base_tree=x"],
                              ["api", "-X", "POST", "repos/robotgamedevelopers/inky/git/refs", "-f", "ref=x"],
                              ["api", "graphql", "-f", "query=mutation { mergePullRequest(input: {}) { clientMutationId } }"]],
            "name the repository": [["pr", "create", "--title", "t", "--body", "b"]],
            "not OWNER/NAME#N": [["pr", "merge", "robotgamedevelopers/nexus#5", "--repo", "robotgamedevelopers/inky"],
                                 ["issue", "view", "robotgamedevelopers/nexus#5"]],
            "github.repo.robotgamedevelopers.nexus": [
                ["pr", "create", "--repo", "robotgamedevelopers/nexus", "--title", "t", "--body", "b"],
                ["pr", "merge", "5", "--repo", "robotgamedevelopers/nexus"],
                ["api", "-X", "POST", "repos/robotgamedevelopers/nexus/issues", "-f", "title=t"]],
        }
        for words, cases in refused.items():
            for args in cases:
                broker_tools.gh_argv(args, gh="/gh")
                with self.assertRaises(ValueError, msg=args) as caught:
                    broker_tools.gh_for_ai(args, "stella", server)
                self.assertIn(words, str(caught.exception), msg=args)
        with self.assertRaises(ValueError) as caught:
            broker_tools.gh_for_ai(["pr", "create", "--repo", "o/r", "--title", "t", "--body", "b"], "stella", server)
        self.assertIn(f"'stella github.repo.o.r' to {server}/tool-grants", str(caught.exception))

    def test_a_grants_file_anyone_else_can_read_or_write_grants_nothing(self):
        for mode in (0o644, 0o620):
            root, _ = self.server("stella github.repo.o.r\n", mode)
            self.assertFalse(broker_tools.tool_granted(str(root), "stella", "github.repo.o.r"))
        root, _ = self.server("stella github.repo.o.r\n")
        self.assertTrue(broker_tools.tool_granted(str(root), "stella", "github.repo.o.r"))
        self.assertFalse(broker_tools.tool_granted(str(root), "johnny", "github.repo.o.r"))
        root, _ = self.server("stella github.repo.o.r extra\n")
        self.assertFalse(broker_tools.tool_granted(str(root), "stella", "github.repo.o.r"))
        self.assertFalse(broker_tools.tool_granted(None, "stella", "github.repo.o.r"))

    def test_the_call_keeps_gh_to_the_ai_and_the_admin_as_before(self):
        root, registry = self.server("")
        seen = []

        async def runner(argv, cwd, timeout=None):
            seen.append(argv)
            return 0, b"", False

        args = {"args": ["workflow", "run", "ci.yml", "--repo", "o/r"]}
        with mock.patch("sys.stderr"):
            ai = asyncio.run(broker_tools.call("nexus_github", args, ai="stella", home=str(root), registry=registry,
                                               runner=runner))
            admin = asyncio.run(broker_tools.call("nexus_github", args, ai="rowan", home=str(root), registry=registry,
                                                  runner=runner, admin=True))
        self.assertTrue(ai["isError"])
        self.assertFalse(admin["isError"])
        self.assertEqual(len(seen), 1)

    def test_the_driver_binds_the_admin_mark_only_for_the_admin(self):
        from nexus_rpc.driver import broker_binding
        self.assertNotIn("admin", broker_binding("codex", False, "stella", "/w", None))
        self.assertTrue(broker_binding("codex", False, "rowan", "/w", None, True)["admin"])
        self.assertIsNone(broker_binding("grok", False, "johnny", "/w", None, False))


if __name__ == "__main__":
    unittest.main()


class SshJobs(unittest.TestCase):
    """nexus_ssh run is a job on the machine that outlives its call (models/SshJob.tla): the call waits up to
    timeoutSeconds and brings the exit code home, or the job id to wait on; the command is never stopped by the call
    ending (Johnny, 2026-12-01: a multi-minute build came back "The call did not finish." with the remote make gone;
    Emma: no timeoutSeconds, a fixed 3 minutes). A fake ssh: the runner answers what the remote script prints. The
    script itself runs for real in the binding's walk (drivers/rpc/ssh_job_walk.py)."""

    def call(self, arguments, answer):
        home = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, home)
        seen = []

        async def runner(argv, cwd, timeout=None):
            seen.append((argv, timeout))
            return answer

        async def ssh(arguments, home, cwd, registry, tmp=()):
            return fleet_ssh_argv(arguments, home, cwd)

        with mock.patch("sys.stderr") as stderr:
            result = asyncio.run(broker_tools.call("nexus_ssh", arguments, ai="johnny", home=str(home), runner=runner,
                                                   ssh=ssh, job=lambda: JOB))
        log = "".join(c.args[0] for c in stderr.write.call_args_list)
        return result, seen, log

    def test_one_run_of_a_job_id_starts_it_however_many_arrive_at_once(self):
        # The real script under /bin/sh, in a home of its own: eight runs of one job id at once, as a retried call
        # overlapping the first. Exactly one starts the job; the others are refused. Its command only writes a file.
        # The run that starts it waits for the job's exit (it is instant), so the job, detached in a session of its
        # own, has stopped writing in the home before the next round and before the home is removed.
        home = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, home)
        env = {"HOME": str(home), "SHELL": "/bin/sh", "PATH": "/usr/bin:/bin:/usr/sbin:/sbin", "LANG": "C"}
        for round in range(5):
            job = f"{round + 1:016x}"
            line = broker_tools.job_command("run", job, 20, f'echo ran >> "{home}/ran-{job}"')
            runs = [subprocess.Popen(["/bin/sh", "-c", line], env=env, cwd=home, stdin=subprocess.DEVNULL,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT) for _ in range(8)]
            said = [run.communicate(timeout=30)[0].decode() for run in runs]
            started = [s for s in said if s.startswith(f"nexus-job-started {job}")]
            refused = [s for s in said if s.startswith(f"nexus-job-refused {job}")]
            self.assertEqual((len(started), len(refused)), (1, 7), said)
            self.assertIn(f"nexus-job-exit {job} 0 ", started[0])
            self.assertEqual((home / f"ran-{job}").read_text(), "ran\n")

    def test_a_run_that_outlives_its_call_is_a_job_and_is_never_stopped(self):
        build = "nova-reserve run -- cmake --build build --parallel"
        result, seen, log = self.call({"action": "run", "host": "hetzner2", "command": build, "timeoutSeconds": 120},
                                      (None, f"nexus-job-started {JOB}\n".encode(), False))
        text = result["content"][0]["text"]
        self.assertFalse(result["isError"], text)
        self.assertIn(f"job {JOB}", text)
        self.assertIn("Nothing was stopped", text)
        self.assertNotIn("did not finish", text)
        argv, timeout = seen[0]
        # The command goes to the machine inside the job script, detached, and the call waits its seconds there.
        self.assertEqual(argv[-1], broker_tools.job_command("run", JOB, 120, build))
        self.assertIn("nohup", argv[-1])
        self.assertEqual(timeout, 120 + broker_tools.JOB_SLACK)
        self.assertIn("tool=nexus_ssh target=hetzner2 command=run result=running", log)

    def test_the_exit_code_comes_home_from_the_run_or_a_later_wait(self):
        done = f"nexus-job-started {JOB}\nnexus-job-exit {JOB} 2 11\nlink failed\n".encode()
        result, seen, log = self.call({"action": "run", "host": "hetzner2", "command": "make"}, (0, done, False))
        self.assertEqual(result, {"content": [{"type": "text", "text": "Exit 2\nlink failed\n"}], "isError": True})
        self.assertEqual(seen[0][1], broker_tools.JOB_SECONDS + broker_tools.JOB_SLACK)
        self.assertIn("command=run result=exit 2", log)
        result, seen, log = self.call({"action": "wait", "host": "hetzner2", "job": JOB, "timeoutSeconds": 0},
                                      (0, f"nexus-job-exit {JOB} 0 3\nok\n".encode(), False))
        self.assertEqual(result, {"content": [{"type": "text", "text": "Exit 0\nok\n"}], "isError": False})
        self.assertEqual(seen[0][0][-1], broker_tools.job_command("wait", JOB, 0))
        self.assertIn("command=wait result=exit 0", log)
        result, _, _ = self.call({"action": "wait", "host": "hetzner2", "job": JOB},
                                 (0, f"nexus-job-running {JOB} 4\nhalf".encode(), False))
        self.assertFalse(result["isError"])
        self.assertIn("Its output so far ends:\nhalf", result["content"][0]["text"])

    def test_a_long_output_keeps_its_end_and_says_where_the_rest_is(self):
        result, _, _ = self.call({"action": "wait", "host": "hetzner2", "job": JOB},
                                 (0, f"nexus-job-exit {JOB} 0 900000\nthe end\n".encode(), False))
        self.assertEqual(result["content"][0]["text"],
                         f"Exit 0\n[earlier output cut: 900000 bytes in all, the whole in ~/.nexus-jobs/{JOB}/out on "
                         "hetzner2]\nthe end\n")

    def test_an_unknown_job_and_a_failed_ssh_say_so(self):
        result, _, _ = self.call({"action": "wait", "host": "hetzner2", "job": JOB}, (0, f"nexus-job-unknown {JOB}\n".encode(), False))
        self.assertTrue(result["isError"])
        self.assertIn(f"hetzner2 has no job {JOB}", result["content"][0]["text"])
        result, _, log = self.call({"action": "run", "host": "hetzner2", "command": "x"},
                                   (255, b"ssh: connect to host hetzner2 port 22: Connection refused\n", False))
        self.assertEqual(result["content"][0]["text"], "Exit 255\nssh: connect to host hetzner2 port 22: Connection refused\n")
        self.assertIn("result=exit 255", log)
        result, _, log = self.call({"action": "run", "host": "hetzner2", "command": "x"}, (None, b"", False))
        self.assertTrue(result["isError"])
        self.assertIn(f"job {JOB}, timeoutSeconds 0", result["content"][0]["text"])
        self.assertIn("result=timeout", log)

    def test_timeout_seconds_and_the_job_are_checked_before_ssh_runs(self):
        schema = next(t for t in broker_tools.TOOLS if t["name"] == "nexus_ssh")["inputSchema"]["properties"]
        self.assertEqual(schema["timeoutSeconds"]["minimum"], 0)
        self.assertNotIn("maximum", schema["timeoutSeconds"], "no ceiling (Glenn, 2026-12-05)")
        self.assertIn("wait", schema["action"]["enum"])
        for bad in ({"action": "run", "host": "hetzner2", "command": "x", "timeoutSeconds": -1},
                    {"action": "run", "host": "hetzner2", "command": "x", "timeoutSeconds": 1.5},
                    {"action": "run", "host": "hetzner2", "command": "x", "timeoutSeconds": True},
                    {"action": "run", "host": "hetzner2", "command": "x", "timeoutSeconds": "60"},
                    {"action": "wait", "host": "hetzner2"},
                    {"action": "wait", "host": "hetzner2", "job": "../../etc"},
                    {"action": "run", "host": "hetzner2", "command": " "}):
            result, seen, _ = self.call(bad, (0, b"", False))
            self.assertTrue(result["isError"], bad)
            self.assertEqual(seen, [], bad)

    def test_unfinished_ssh_jobs_are_declared_and_released_on_the_ledger(self):
        home = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, home)
        ledger_calls = []

        async def ledger(tool_name, args):
            ledger_calls.append((tool_name, dict(args)))
            if args["action"] == "declare":
                return {"isError": False, "content": [{"type": "text", "text": "Declared own-4: " + args["what"]}]}
            if args["action"] == "list":
                return {"isError": False, "content": [{"type": "text", "text":
                    f"[nexus: your ledger]\nWhat you left running:\n- own-9: nexus_ssh job {JOB} on hetzner2: sleep 60 "
                    f"(declared 2026-12-06T00:00:00Z). To stop: nexus_ssh action wait, host hetzner2, job {JOB}."}]}
            if args["action"] == "release":
                return {"isError": False, "content": [{"type": "text", "text": f"Released {args['id']}"}]}
            raise AssertionError(args)

        async def ssh(arguments, h, cwd, reg, tmp=()):
            return fleet_ssh_argv(arguments, h, cwd)

        def call_with(arguments, answer, *, jobs, use_ledger=ledger):
            async def runner(argv, cwd, timeout=None):
                return answer

            return asyncio.run(broker_tools.call(
                "nexus_ssh", arguments, ai="johnny", home=str(home), runner=runner, ssh=ssh, job=lambda: JOB,
                ledger=use_ledger, ssh_jobs=jobs))

        jobs = {}
        cmd = "  echo one\n\x07echo\ttwo  " + ("z" * 200)
        res = call_with({"action": "run", "host": "hetzner2", "command": cmd},
                        (None, f"nexus-job-started {JOB}\n".encode(), False), jobs=jobs)
        self.assertFalse(res["isError"])
        self.assertEqual(len(ledger_calls), 1)
        tool_name, decl = ledger_calls[0]
        self.assertEqual(tool_name, "nexus_own")
        self.assertEqual(decl["action"], "declare")
        self.assertEqual(decl["how_to_stop"], f"nexus_ssh action wait, host hetzner2, job {JOB}")
        self.assertLessEqual(len(decl["what"]), 180)
        self.assertTrue(decl["what"].startswith(f"nexus_ssh job {JOB} on hetzner2: echo one echo two "))
        self.assertFalse(any(ord(c) < 0x20 or ord(c) == 0x7f for c in decl["what"]))
        self.assertEqual(jobs, {("hetzner2", JOB): "own-4"})

        # Still running or transport failure on wait does not release.
        call_with({"action": "wait", "host": "hetzner2", "job": JOB},
                  (0, f"nexus-job-running {JOB} 0\n".encode(), False), jobs=jobs)
        call_with({"action": "wait", "host": "hetzner2", "job": JOB},
                  (255, b"ssh: connect to host hetzner2: Connection refused\n", False), jobs=jobs)
        call_with({"action": "wait", "host": "hetzner2", "job": JOB}, (None, b"", False), jobs=jobs)
        self.assertEqual(len(ledger_calls), 1)

        # Wait observing completion (even non-zero exit) releases from the in-memory map without querying list.
        res = call_with({"action": "wait", "host": "hetzner2", "job": JOB},
                        (0, f"nexus-job-exit {JOB} 2 3\nno\n".encode(), False), jobs=jobs)
        self.assertTrue(res["isError"])
        self.assertEqual(ledger_calls[1], ("nexus_own", {"action": "release", "id": "own-4"}))
        self.assertEqual(jobs, {})

        # After a driver restart (empty in-memory map), wait falls back to ledger list and releases matching own-<n>.
        ledger_calls.clear()
        res = call_with({"action": "wait", "host": "hetzner2", "job": JOB},
                        (0, f"nexus-job-exit {JOB} 0 3\nok\n".encode(), False), jobs={})
        self.assertFalse(res["isError"])
        self.assertEqual(ledger_calls, [
            ("nexus_own", {"action": "list"}),
            ("nexus_own", {"action": "release", "id": "own-9"}),
        ])

        # Ledger errors/exceptions are best-effort and never fail nexus_ssh.
        async def failing_ledger(tool_name, args):
            raise RuntimeError("ledger down")

        res = call_with({"action": "run", "host": "hetzner2", "command": "sleep 5"},
                        (None, f"nexus-job-started {JOB}\n".encode(), False), jobs={}, use_ledger=failing_ledger)
        self.assertFalse(res["isError"])
