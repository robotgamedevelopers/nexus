import os
import tempfile
import unittest
from pathlib import Path

from unittest import mock


from nexus_rpc.project_tools import (COMMAND, SYSTEM_PATH, developer_bin, github_route, guarded, login_path, permission,
                                     room_setup, shell_command, ssh_stand_ins, toolchain_reads, workspace_root)


def _layout(tmp):
    """A login with an SDK whose bin links into its toolchains, and a private folder with a toolchain of its own."""
    home = Path(tmp).resolve() / "home"
    sdk = home / "sdk"
    for folder in ("sdk/bin", "sdk/go1/bin", "sdk/go1/pkg/tool", "sdk/dotnet1", ".config/tool/bin", "go/bin"):
        (home / folder).mkdir(parents=True)
    (sdk / "go1/bin/go").write_text(f"#!/bin/sh\ncat {sdk}/go1/pkg/tool/marker\n")
    (sdk / "go1/bin/go").chmod(0o755)
    (sdk / "go1/pkg/tool/marker").write_text("toolchain root read\n")
    (sdk / "dotnet1/dotnet").write_text("")
    (home / ".config/tool/bin/private").write_text("")
    (sdk / "bin/go").symlink_to("../go1/bin/go")
    (sdk / "bin/dotnet").symlink_to(sdk / "dotnet1/dotnet")
    (sdk / "bin/private").symlink_to(home / ".config/tool/bin/private")
    (sdk / "bin/dangling").symlink_to(sdk / "missing/bin/x")
    (home / "go/bin/go").symlink_to(sdk / "go1/bin/go")
    return home, sdk


class RoomEnvironment(unittest.TestCase):
    def test_path_is_the_login_shell_startup_path_with_only_absolute_folders(self):
        with tempfile.TemporaryDirectory() as tmp:
            shell = Path(tmp) / "shell"
            # Startup files may print; only the PATH after the marker counts, and "." never does.
            shell.write_text("#!/bin/sh\necho startup noise\nPATH=/sdk/bin:.:/home/.local/bin:$PATH\n"
                             "export PATH\nexec /bin/sh \"$@\"\n")
            shell.chmod(0o755)
            path = login_path(str(shell), tmp).split(":")
            self.assertEqual(path[:2], ["/sdk/bin", "/home/.local/bin"])
            self.assertNotIn(".", path)
            self.assertEqual(path[2:], SYSTEM_PATH.split(":"))
            failing = Path(tmp) / "failing"
            failing.write_text("#!/bin/sh\nexit 1\n")
            failing.chmod(0o755)
            self.assertEqual(login_path(str(failing), tmp), SYSTEM_PATH)
            self.assertEqual(login_path(str(Path(tmp) / "missing"), tmp), SYSTEM_PATH)
            self.assertEqual(login_path("relative/sh", tmp), SYSTEM_PATH)

    def test_reads_are_each_path_folder_and_the_toolchains_its_links_lead_to(self):
        with tempfile.TemporaryDirectory() as tmp:
            home, sdk = _layout(tmp)
            path = ":".join([str(sdk / "bin"), str(home / "go/bin"), str(home), "relative", "/usr/bin",
                             str(home / "absent")])
            reads = toolchain_reads(path, [home / ".config"], home)
            self.assertEqual(reads, [sdk / "bin", sdk / "dotnet1", sdk / "go1", home / "go/bin"])
            # Never the protected folder a link leads into, the home itself, or a folder the wall already reads.
            for refused in (home / ".config/tool", home / ".config", home, Path("/usr/bin")):
                self.assertNotIn(refused, reads)
            # A keep-out over the toolchain takes it out too.
            self.assertNotIn(sdk / "go1", toolchain_reads(path, [home / ".config", sdk / "go1"], home))

    def test_room_setup_uses_real_folders_and_adds_the_github_route(self):
        with tempfile.TemporaryDirectory() as tmp:
            home, sdk = _layout(tmp)
            (home / "link").symlink_to(sdk)
            gh = home / "gh-review"
            gh.mkdir()
            route = '{"repository": "org/project", "ghConfig": "%s"}' % gh
            with mock.patch.dict(os.environ, {"HOME": str(home)}):
                setup = room_setup([], home / ".nexus/account", route, path=f"{home}/link/bin:/usr/bin")
                plain = room_setup([], None, None, path="/usr/bin", reserve=lambda: None)
            self.assertEqual(setup["path"], developer_bin(f"{sdk}/bin:/usr/bin"))
            self.assertEqual(setup["reads"], [sdk / "bin", sdk / "dotnet1", sdk / "go1", gh])
            self.assertEqual(setup["env"]["GH_CONFIG_DIR"], str(gh))
            self.assertEqual(plain, {"path": developer_bin("/usr/bin"), "reads": [], "env": {}, "reserve": None,
                                     "writes": []})

    def test_the_developer_directorys_bin_goes_just_before_usr_bin_on_a_mac(self):
        # Stella, 2026-12-08: python3 in the default shell printed xcodebuild's FSEvents and DARWIN_USER_CACHE_DIR
        # warnings before the script ran. /usr/bin's python3 is an xcrun shim; the developer directory's is the program
        # it runs, which the wall already reads. Just before /usr/bin: a python3 earlier on the person's PATH still wins.
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            developer = base / "Xcode.app/Contents/Developer"
            (developer / "usr/bin").mkdir(parents=True)
            link = base / "xcode_select_link"
            link.symlink_to(developer)
            bin_ = f"{developer}/usr/bin"
            self.assertEqual(developer_bin("/opt/homebrew/bin:/usr/bin:/bin", link, "darwin"),
                             f"/opt/homebrew/bin:{bin_}:/usr/bin:/bin")
            # Once, wherever it already was; at the end when there is no /usr/bin.
            self.assertEqual(developer_bin(f"{bin_}:/sdk/bin:/usr/bin", link, "darwin"), f"/sdk/bin:{bin_}:/usr/bin")
            self.assertEqual(developer_bin("/sdk/bin", link, "darwin"), f"/sdk/bin:{bin_}")
            # A link relative to its folder, as xcode-select may write it.
            relative = base / "relative_link"
            relative.symlink_to("Xcode.app/Contents/Developer")
            self.assertEqual(developer_bin("/usr/bin", relative, "darwin"), f"{bin_}:/usr/bin")
            # Not a Mac, no link, or a developer directory with no usr/bin: the PATH as it was.
            self.assertEqual(developer_bin("/usr/bin", link, "linux"), "/usr/bin")
            self.assertEqual(developer_bin("/usr/bin", base / "missing", "darwin"), "/usr/bin")
            bare = base / "bare_link"
            bare.symlink_to(base)
            self.assertEqual(developer_bin("/usr/bin", bare, "darwin"), "/usr/bin")
            # The room's shell takes it, after its reads: the wall reads the developer directory without a grant.
            with mock.patch("nexus_rpc.project_tools.developer_bin", lambda path: developer_bin(path, link, "darwin")):
                setup = room_setup([], None, None, path="/usr/bin", reserve=lambda: None)
            self.assertEqual(setup["path"], f"{bin_}:/usr/bin")
            self.assertEqual(setup["reads"], [])

    def test_nova_stand_ins_go_first_on_the_room_and_harness_path(self):
        from nexus_rpc.account_runtime import process_env
        with tempfile.TemporaryDirectory() as tmp:
            here = Path(tmp).resolve() / "stand-ins"
            here.mkdir()
            with mock.patch.dict(os.environ, {"NEXUS_NOVA_STAND_INS": str(here)}):
                setup = room_setup([], None, None, path="/usr/bin")
                harness = process_env("codex", Path(tmp))
            self.assertEqual(setup["path"], developer_bin(f"{here}:/usr/bin"))
            self.assertIn(here, setup["reads"])
            self.assertEqual(harness["PATH"], f"{here}:{os.defpath}")
            with mock.patch.dict(os.environ, {"NEXUS_NOVA_STAND_INS": "relative"}):
                self.assertEqual(room_setup([], None, None, path="/usr/bin")["path"], developer_bin("/usr/bin"))
                self.assertEqual(process_env("codex", Path(tmp))["PATH"], os.defpath)

    def test_github_route_is_the_ai_gh_login_and_its_repository_over_https(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp).resolve()
            gh = home / ".config/gh-review"
            gh.mkdir(parents=True)
            (home / ".ssh").mkdir()
            with mock.patch.dict(os.environ, {"HOME": str(home)}):
                self.assertIsNone(github_route(None))
                route = github_route('{"repository": "org/project", "ghConfig": "%s", "bench": "b"}' % gh)
                self.assertEqual(route["reads"], [gh])
                env = route["env"]
                self.assertEqual(env["GH_CONFIG_DIR"], str(gh))
                self.assertEqual(env["GH_PROMPT_DISABLED"], "1")
                self.assertEqual(env["GIT_CONFIG_COUNT"], "2")
                self.assertEqual((env["GIT_CONFIG_KEY_0"], env["GIT_CONFIG_VALUE_0"]),
                                 ("credential.https://github.com.helper", "!gh auth git-credential"))
                self.assertEqual((env["GIT_CONFIG_KEY_1"], env["GIT_CONFIG_VALUE_1"]),
                                 ("url.https://github.com/org/project.git.insteadOf", "git@github.com:org/project.git"))
                for bad in ('{"repository": "org/../x", "ghConfig": "%s"}' % gh,
                            '{"repository": "org/project", "ghConfig": "relative"}',
                            '{"repository": "org/project"}',
                            '{"repository": "org/project", "ghConfig": "%s"}' % home,
                            '{"repository": "org/project", "ghConfig": "%s"}' % (home / ".ssh"),
                            '{"repository": "org/project", "ghConfig": "%s"}' % (home / "absent")):
                    with self.subTest(route=bad), self.assertRaises((ValueError, OSError)):
                        github_route(bad)

    def test_shell_command_grants_reads_and_passes_the_route_environment(self):
        setup = {"path": "/sdk/bin:/usr/bin", "reads": [Path("/sdk/bin"), Path("/sdk/go1")],
                 "env": {"GH_CONFIG_DIR": "/gh", "GIT_CONFIG_COUNT": "0"}}
        argv, env = shell_command("/wall", "/root", "/scratch", "go version", setup, platform="linux")
        caches = ["PYTHONPYCACHEPREFIX", "XDG_CACHE_HOME", "GOCACHE", "npm_config_cache"]
        self.assertEqual(argv, ["/wall", "--read", "/sdk/bin", "--read", "/sdk/go1", "--write", "/root",
                                "--write", "/scratch", "--env", "TMPDIR", "--env", "TMPPREFIX",
                                *[a for name in caches for a in ("--env", name)], "--env", "GH_CONFIG_DIR",
                                "--env", "GIT_CONFIG_COUNT", "--", "/bin/sh", "-c", "go version"])
        darwin_argv, _ = shell_command("/wall", "/root", "/scratch", "go version", setup, platform="darwin")
        for rel in (".git/hooks", ".git/config", ".git/commondir", ".mcp.json", ".claude"):
            idx = darwin_argv.index(f"/root/{rel}")
            self.assertEqual(darwin_argv[idx - 1], "--deny-write")
        self.assertEqual(env, {"PATH": "/sdk/bin:/usr/bin", "HOME": "/scratch", "TMPDIR": "/scratch",
                               "TMPPREFIX": "/scratch/zsh", "PYTHONPYCACHEPREFIX": "/scratch/pycache",
                               "XDG_CACHE_HOME": "/scratch/cache", "GOCACHE": "/scratch/go-build",
                               "npm_config_cache": "/scratch/npm", "LANG": "en_US.UTF-8", "GH_CONFIG_DIR": "/gh",
                               "GIT_CONFIG_COUNT": "0"})
        # The driver's own environment (the server's) never reaches a walled command, whatever it holds.
        with mock.patch.dict(os.environ, {"GH_TOKEN": "x", "AWS_SECRET_ACCESS_KEY": "x", "SSH_AUTH_SOCK": "/agent"}):
            argv, env = shell_command("/wall", "/root", "/scratch", "pwd")
        self.assertEqual(set(env), {"PATH", "HOME", "TMPDIR", "TMPPREFIX", "LANG", *caches})
        self.assertEqual(env["PATH"], SYSTEM_PATH)
        self.assertNotIn("--read", argv)

    def test_shell_command_writes_the_github_grant_directory(self):
        # The wall reaches a unix socket only inside a --write: the grant's sockets (git_grant.py).
        setup = {"path": "/usr/bin", "reads": [], "env": {"GIT_CONFIG_COUNT": "1"}, "writes": [Path("/private/var/tmp/nexus-git-x")]}
        argv, env = shell_command("/wall", "/root", "/scratch", "git push", setup)
        self.assertEqual(argv[argv.index("/scratch") + 1:argv.index("/scratch") + 3], ["--write", "/private/var/tmp/nexus-git-x"])
        self.assertEqual(env["GIT_CONFIG_COUNT"], "1")

    def test_shell_command_writes_nova_reserve_dir_and_nothing_else_of_var_tmp(self):
        # Johnny, 2026-11-30: nova-reserve in the project shell failed "open /var/tmp/nova-reserve/gate: operation not
        # permitted" (exit 2): the wall granted the project, the scratch and the GitHub grant, never this directory.
        with tempfile.TemporaryDirectory() as tmp:
            reserve = Path(tmp).resolve() / "nova-reserve"
            reserve.mkdir()
            setup = room_setup([], None, None, path="/usr/bin", reserve=lambda: reserve)
            self.assertEqual(setup["reserve"], reserve)
            argv, _ = shell_command("/wall", "/root", "/scratch", "nova-reserve status", setup)
            self.assertEqual(argv[argv.index("/scratch") + 1:argv.index("/scratch") + 3], ["--write", str(reserve)])
            writes = [argv[i + 1] for i, a in enumerate(argv) if a == "--write"]
            self.assertEqual(writes, ["/root", "/scratch", str(reserve)])
        # A machine with none: nothing more is written.
        argv, _ = shell_command("/wall", "/root", "/scratch", "pwd",
                                room_setup([], None, None, path="/usr/bin", reserve=lambda: None))
        self.assertEqual([argv[i + 1] for i, a in enumerate(argv) if a == "--write"], ["/root", "/scratch"])

    def test_shell_command_writes_only_the_ais_own_tmp_never_a_shared_one(self):
        # Owner's security sweep, 2026-11-30: tmp in every wall is a per-AI tmp, never /tmp or /private/tmp (a stale
        # scratchpad there held the person's keys). The shell's scratch is its TMPDIR and the one temporary directory
        # written; no --write names a shared one and no --deny-sockets is needed for one.
        argv, env = shell_command("/wall", "/root", "/scratch/ai", "touch /tmp/x")
        writes = [argv[i + 1] for i, a in enumerate(argv) if a == "--write"]
        self.assertEqual(writes, ["/root", "/scratch/ai"])
        self.assertEqual(env["TMPDIR"], "/scratch/ai")
        self.assertNotIn("--deny-sockets", argv)
        for shared in ("/tmp", "/private/tmp", "/var/tmp", "/var/folders", "/private/var/folders"):
            self.assertFalse(any(w == shared or w.startswith(shared + "/") for w in writes), (shared, writes))

    def test_nova_reserve_dir_is_its_real_path_and_never_a_link(self):
        from nexus_rpc.account_runtime import NOVA_RESERVE_DIR, nova_reserve_dir
        self.assertEqual(NOVA_RESERVE_DIR, "/var/tmp/nova-reserve")
        with tempfile.TemporaryDirectory() as tmp:
            real = Path(tmp).resolve()
            (real / "var").mkdir()
            (real / "link").symlink_to(real / "var")
            # By its real path: the wall matches real paths (macOS: /var is /private/var).
            (real / "var/nova-reserve").mkdir()
            self.assertEqual(nova_reserve_dir(str(real / "link/nova-reserve")), real / "var/nova-reserve")
            # A link in its place could point the grant anywhere (the home directory): never granted.
            (real / "var/nova-reserve").rmdir()
            (real / "var/nova-reserve").symlink_to(real)
            self.assertIsNone(nova_reserve_dir(str(real / "var/nova-reserve")))
            (real / "var/nova-reserve").unlink()
            (real / "var/nova-reserve").write_text("")
            self.assertIsNone(nova_reserve_dir(str(real / "var/nova-reserve")))
            self.assertIsNone(nova_reserve_dir(str(real / "var/absent")))
            self.assertIsNone(nova_reserve_dir(str(real / "absent/nova-reserve")))

    def test_extra_directories_are_the_walls_writes_and_reads(self):
        # ais.json's writable_dirs and readable_dirs, for every harness that works in this shell (the Nexus parity
        # audit, 2026-11-30: Grok, Muse and Antigravity were refused them).
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            home, cache, docs = root / "home", root / "cache", root / "docs"
            for d in (home / ".ssh", cache, docs):
                d.mkdir(parents=True)
            (root / "docs-link").symlink_to(docs)
            with mock.patch.dict(os.environ, {"HOME": str(home)}):
                setup = room_setup([], None, None, path="/usr/bin", reserve=lambda: None, write_dirs=[str(cache)],
                                   read_dirs=[str(root / "docs-link")])
                self.assertEqual(setup["writes"], [cache])
                self.assertEqual(setup["reads"], [docs])
                argv, _ = shell_command("/wall", "/root", "/scratch", "ls", setup)
                self.assertEqual(argv[:3], ["/wall", "--read", str(docs)])
                self.assertEqual([argv[i + 1] for i, a in enumerate(argv) if a == "--write"][:3],
                                 ["/root", "/scratch", str(cache)])
                # The home itself, a protected directory, the account, a keep-out, a relative or missing path: refused.
                for bad, keep in ((str(home), []), (str(root), []), (str(home / ".ssh"), []), (str(cache), [str(cache)]),
                                  ("cache", []), (str(root / "missing"), [])):
                    for key in ("write_dirs", "read_dirs"):
                        with self.subTest(bad=bad, key=key), self.assertRaises(ValueError):
                            room_setup(keep, None, None, path="/usr/bin", **{key: [bad]})

    def test_shell_git_runs_the_push_guard_the_launcher_gave(self):
        # nexus_policy push_guard gives the driver core.hooksPath among its git settings; the shell's git gets it after
        # the GitHub grant's own settings, and the wall reads the guard (its hooks, its nova-fleet and its rules).
        grant = {"GIT_CONFIG_COUNT": "2", "GIT_CONFIG_KEY_0": "protocol.ext.allow", "GIT_CONFIG_VALUE_0": "user",
                 "GIT_CONFIG_KEY_1": "url.x.insteadOf", "GIT_CONFIG_VALUE_1": "git@github.com:"}
        setup = {"path": "/usr/bin", "reads": [Path("/sdk")], "env": dict(grant)}
        launcher = {"GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": "core.hooksPath",
                    "GIT_CONFIG_VALUE_0": "/guard/git-hooks"}
        setup = guarded(setup, launcher)
        self.assertEqual(setup["env"], {**grant, "GIT_CONFIG_COUNT": "3", "GIT_CONFIG_KEY_2": "core.hooksPath",
                                        "GIT_CONFIG_VALUE_2": "/guard/git-hooks"})
        self.assertEqual(setup["reads"], [Path("/sdk"), Path("/guard")])
        argv, env = shell_command("/wall", "/root", "/scratch", "git push", setup)
        self.assertIn("--read", argv)
        self.assertEqual(argv[argv.index("/guard") - 1], "--read")
        for name in ("GIT_CONFIG_COUNT", "GIT_CONFIG_KEY_2", "GIT_CONFIG_VALUE_2"):
            self.assertEqual(argv[argv.index(name) - 1], "--env")
        self.assertEqual(env["GIT_CONFIG_VALUE_2"], "/guard/git-hooks")
        # No guard given: the setup is as it was.
        bare = {"path": "/usr/bin", "reads": [], "env": dict(grant)}
        self.assertEqual(guarded(bare, {}), bare)

    def test_admin_shell_runs_with_no_wall_in_the_login_home(self):
        # ais.json's admin (--no-sandbox): the command runs as itself, with the login's HOME, never the wall.
        argv, env = shell_command(None, "/root", "/scratch", "pwd", {"path": "/usr/bin", "reads": [], "env": {}})
        self.assertEqual(argv, ["/bin/sh", "-c", "pwd"])
        self.assertEqual(env["HOME"], os.environ["HOME"])
        self.assertEqual((env["PATH"], env["TMPDIR"]), ("/usr/bin", "/scratch"))


def helper_missing(var, binary, source):
    """Why the helper binary environment variable `var` names cannot run, in one line naming the binary, which way it
    is missing and the fix (build it from `source` as CI does, ci.yml); None when it can."""
    path = os.environ.get(var)
    fix = f"build it: cd {source} && go build -o <dir>/{binary} . ; then export {var}=<dir>/{binary}"
    if not path:
        return f"this test needs the {binary} binary and {var} is not set; {fix}"
    if not os.path.exists(path):
        return f"this test needs the {binary} binary and {var}={path} does not exist; {fix}"
    if not os.path.isfile(path) or not os.access(path, os.X_OK):
        return f"this test needs the {binary} binary and {var}={path} is not an executable file; {fix}"
    return None


def built(var, binary, source):
    """The helper binary `var` names. Missing, the test fails (never skips: a skip fails CI's tier as well, and says
    less) with one line naming the binary, which way it is missing and the fix (helper_missing)."""
    why = helper_missing(var, binary, source)
    if why:
        raise AssertionError(why)
    return os.environ[var]


def _wall():
    """The packaged wall, built from tools/sandbox as nexus-server's is (CMakeLists.txt): NEXUS_TEST_SANDBOX names it."""
    return Path(built("NEXUS_TEST_SANDBOX", "nexus-sandbox", "tools/sandbox"))


class HelperMissing(unittest.TestCase):
    """The failure a test gives without its helper binary is one line naming the binary, the cause and the fix
    (planted: unset, a path that is not there, a file that does not run, a directory); nothing is run."""

    def test_each_way_a_helper_is_missing_is_named_in_one_line_with_the_fix(self):
        with tempfile.TemporaryDirectory(dir=os.getcwd()) as d:
            plain = os.path.join(d, "nexus-sandbox")
            Path(plain).write_text("")
            os.chmod(plain, 0o644)
            for path, cause in ((None, "is not set"), ("", "is not set"), (os.path.join(d, "gone"), "does not exist"),
                                (plain, "is not an executable file"), (d, "is not an executable file")):
                with self.subTest(path=path), mock.patch.dict(os.environ, {} if path is None else {"NEXUS_TEST_X": path}):
                    if path is None:
                        os.environ.pop("NEXUS_TEST_X", None)
                    why = helper_missing("NEXUS_TEST_X", "nexus-sandbox", "tools/sandbox")
                    self.assertIn("needs the nexus-sandbox binary", why)
                    self.assertIn("NEXUS_TEST_X", why)
                    self.assertIn(cause, why)
                    self.assertIn("cd tools/sandbox && go build -o <dir>/nexus-sandbox .", why)
                    self.assertNotIn("\n", why)
                    with self.assertRaisesRegex(AssertionError, "nexus-sandbox binary"):
                        built("NEXUS_TEST_X", "nexus-sandbox", "tools/sandbox")
            os.chmod(plain, 0o755)
            with mock.patch.dict(os.environ, {"NEXUS_TEST_X": plain}):
                self.assertIsNone(helper_missing("NEXUS_TEST_X", "nexus-sandbox", "tools/sandbox"))
                self.assertEqual(built("NEXUS_TEST_X", "nexus-sandbox", "tools/sandbox"), plain)


class RealWall(unittest.IsolatedAsyncioTestCase):
    async def test_linked_toolchain_on_the_path_runs_inside_the_wall(self):
        import asyncio
        from nexus_rpc.project_tools import shell

        wall = _wall()
        with tempfile.TemporaryDirectory() as tmp:
            home, sdk = _layout(tmp)
            root, scratch = Path(tmp).resolve() / "project", Path(tmp).resolve() / "scratch"
            root.mkdir()
            scratch.mkdir()
            setup = room_setup([], None, None, path=f"{sdk}/bin:{SYSTEM_PATH}")
            result = await asyncio.wait_for(shell(wall, root, scratch, "go", setup), 60)
            self.assertFalse(result["isError"], result)
            self.assertIn("toolchain root read", result["content"][0]["text"])
            # Without the grants the same link is outside the wall.
            refused = await asyncio.wait_for(shell(wall, root, scratch, f"{sdk}/bin/go"), 60)
            self.assertTrue(refused["isError"])

    async def test_ssh_scp_and_sftp_in_the_wall_name_nexus_ssh_and_git_keeps_its_own_ssh(self):
        # Emma, 2026-12-01: a script run in project_shell that shells out to `ssh <bench>` failed with an opaque
        # key-permission error. The wall holds no key, so ssh there names the tool that has one; a GIT_SSH_COMMAND
        # the AI sets is git's own and still runs.
        import asyncio
        from nexus_rpc.project_tools import shell

        wall = _wall()
        with tempfile.TemporaryDirectory() as tmp:
            bin_dir, root, scratch = (Path(tmp).resolve() / name for name in ("stand-ins", "project", "s"))
            for folder in (bin_dir, root, scratch):
                folder.mkdir()
            ssh_stand_ins(bin_dir)
            setup = {"path": f"{bin_dir}:{SYSTEM_PATH}", "reads": [bin_dir], "env": {}}
            for command, tool in (("ssh amd-1 uptime", "run"), ("scp out.txt amd-1:/tmp/", "copy_to"),
                                  ("sftp amd-1", "copy_from")):
                result = await asyncio.wait_for(shell(wall, root, scratch, f"{command}; echo rc=$?", setup), 60)
                text = result["content"][0]["text"]
                self.assertIn("nexus_ssh", text, command)
                self.assertIn(tool, text, command)
                self.assertIn("rc=255", text, command)
                self.assertNotIn("Permission denied", text, command)
            result = await asyncio.wait_for(shell(wall, root, scratch, "git init -q r && cd r && GIT_SSH_COMMAND='printf "
                                                                       "own-ssh >&2; :' git ls-remote git@bench.invalid:o/r.git; true", setup), 60)
            self.assertIn("own-ssh", result["content"][0]["text"])

    async def test_python3_runs_cleanly_in_the_default_shell(self):
        # Stella, 2026-12-08: /usr/bin/python3 in the wall printed "xcodebuild ... DVTFilePathFSEvents: Failed to start fs
        # event stream" and a DARWIN_USER_CACHE_DIR error before the script's own output: the xcrun shim, with each
        # turn's fresh tmp holding no xcrun cache, starts xcodebuild, whose watchers and caches the wall denies. The
        # default shell's PATH (room_setup) finds the developer directory's python3 first, which needs no xcrun.
        import asyncio
        from nexus_rpc.project_tools import shell

        wall = _wall()
        with tempfile.TemporaryDirectory() as tmp:
            root, scratch = Path(tmp).resolve() / "project", Path(tmp).resolve() / "scratch"
            root.mkdir()
            scratch.mkdir()
            setup = room_setup([], None, None, path=SYSTEM_PATH.replace("/opt/homebrew/bin:/usr/local/bin:", ""),
                               reserve=lambda: None)
            result = await asyncio.wait_for(shell(wall, root, scratch, "python3 -c 'print(6 * 7)'", setup), 60)
            text = result["content"][0]["text"]
            self.assertFalse(result["isError"], text)
            self.assertTrue(text.startswith("Exit 0\n42\n"), text)
            for noise in ("xcodebuild", "FSEvents", "DARWIN_USER_CACHE_DIR", "xcrun"):
                self.assertNotIn(noise, text)

    async def test_nova_reserve_dir_is_written_and_nothing_beside_it(self):
        # The reservation's gate and slot locks are written inside the wall; a file beside the directory is not.
        import asyncio
        from nexus_rpc.project_tools import shell

        wall = _wall()
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            root, scratch, machine = base / "project", base / "scratch", base / "var-tmp"
            reserve = machine / "nova-reserve"
            for folder in (root, scratch, reserve):
                folder.mkdir(parents=True)
            setup = {"path": SYSTEM_PATH, "reads": [], "env": {}, "reserve": reserve}
            result = await asyncio.wait_for(shell(wall, root, scratch, f": > {reserve}/gate", setup), 60)
            self.assertFalse(result["isError"], result)
            self.assertTrue((reserve / "gate").exists())
            beside = await asyncio.wait_for(shell(wall, root, scratch, f": > {machine}/other", setup), 60)
            self.assertTrue(beside["isError"], beside)
            self.assertFalse((machine / "other").exists())
            # Without the grant the gate is refused, as nova-reserve's was (operation not permitted).
            (reserve / "gate").unlink()
            refused = await asyncio.wait_for(shell(wall, root, scratch, f": > {reserve}/gate", {**setup, "reserve": None}), 60)
            self.assertTrue(refused["isError"], refused)


    async def test_a_shared_tmp_is_not_written_and_the_own_tmp_is(self):
        import asyncio
        from nexus_rpc.project_tools import shell

        wall = _wall()
        with tempfile.TemporaryDirectory() as tmp, tempfile.TemporaryDirectory(dir="/tmp", prefix="nexus-t") as shared:
            root, scratch = Path(tmp).resolve() / "project", Path(tmp).resolve() / "scratch"
            root.mkdir()
            scratch.mkdir()
            shared = Path(shared).resolve()
            own = await asyncio.wait_for(shell(wall, root, scratch, f"echo kept > {scratch}/f && cat {scratch}/f"), 60)
            self.assertFalse(own["isError"], own)
            result = await asyncio.wait_for(shell(wall, root, scratch, f"echo x > {shared}/f"), 60)
            self.assertTrue(result["isError"], result)
            self.assertRegex(result["content"][0]["text"], "Operation not permitted|Permission denied|Read-only")
            self.assertFalse((shared / "f").exists())


    async def test_tmpdir_is_the_conversations_own_and_another_conversations_is_refused(self):
        # Johnny, 2026-12-01 18:55Z, carried into the inside review of 2026-12-02: "/tmp writes from the shell tool are
        # refused". Fixed for /tmp by name before release (v0.2.17); this holds the temp-directory contract whole: the
        # shell's TMPDIR is its own conversation's scratch, where mktemp (plain, -d and -t) and a here-document land,
        # and a shared /tmp is not written; another conversation's scratch and the home directory are not.
        import asyncio
        from nexus_rpc.codex_account import user_temp_dir
        from nexus_rpc.project_tools import shell

        wall = _wall()
        with tempfile.TemporaryDirectory(dir=user_temp_dir()) as tmp, \
                tempfile.TemporaryDirectory(dir="/tmp", prefix="nexus-t") as shared:
            base = Path(tmp).resolve()
            root, scratch, theirs, home = (base / n for n in ("project", "nx-work-mine", "nx-work-theirs", "home"))
            for folder in (root, scratch, theirs, home):
                folder.mkdir()
            script = ('echo "TMPDIR=$TMPDIR"; mktemp; mktemp -d; '
                      'mktemp -t nexus; '
                      f'cat <<EOF\nheredoc\nEOF\necho kept > {scratch}/f && cat {scratch}/f')
            ok = await asyncio.wait_for(shell(wall, root, scratch, script), 60)
            self.assertFalse(ok["isError"], ok)
            text = ok["content"][0]["text"].splitlines()
            lines = text[text.index(f"TMPDIR={scratch}"):]
            for made in lines[1:4]:
                self.assertTrue(made.startswith(str(scratch) + "/"), lines)
            self.assertEqual(lines[4:6], ["heredoc", "kept"])
            for command in (f"echo x > {theirs}/f", f"ls {theirs}", f"echo x > {home}/f"):
                with self.subTest(command=command):
                    refused = await asyncio.wait_for(shell(wall, root, scratch, command), 60)
                    self.assertTrue(refused["isError"], refused)
                    self.assertIn("Operation not permitted", refused["content"][0]["text"])
            self.assertEqual(list(theirs.iterdir()), [])


MINE = "0b7e4c1a-1111-4222-8333-444455556666"
THEIRS = "9d1a780f-f85f-46e6-9a74-4e1b5cbabf34"


def _antigravity(tmp):
    """A server home with an Antigravity account: two conversations' brain directories, the served tools' schemas,
    and its login beside them."""
    server = Path(tmp).resolve()
    account = server / ".nexus/server/harness/antigravity/main"
    data = account / ".gemini/antigravity-cli"
    for folder in (f"brain/{MINE}/.system_generated/steps/7", f"brain/{THEIRS}", "mcp/nexus_project"):
        (data / folder).mkdir(parents=True)
    (data / f"brain/{MINE}/.system_generated/steps/7/output.txt").write_text("overflow\n")
    (data / f"brain/{THEIRS}/secret.txt").write_text("theirs\n")
    (data / "mcp/nexus_project/project_shell.json").write_text("{}\n")
    (data / "antigravity-oauth-token").write_text("token\n")
    return server, account, data


class AntigravityGrants(unittest.TestCase):
    """Emma, 2026-12-02: an MCP output over about 8 KB goes to <appDataDir>/brain/<conversation>/.system_generated/
    steps/<N>/output.txt, and the nexus-worker sub-agents' tool schemas are in <appDataDir>/mcp/nexus_project; the wall
    let the AI read neither. It now reads its own conversation's directory and those schemas, and writes neither: nothing
    more."""

    def test_the_grant_is_exactly_this_conversations_directory_and_the_served_schemas(self):
        from nexus_rpc.project_tools import antigravity_grants
        with tempfile.TemporaryDirectory() as tmp:
            server, account, data = _antigravity(tmp)
            reads = antigravity_grants(account, MINE, server)
            self.assertEqual(reads, [data / "mcp/nexus_project", data / "brain" / MINE])
            # Never another conversation, brain/ whole, the data directory, or the login beside it.
            for path in (data / "brain" / THEIRS, data / "brain", data, account, data / "mcp"):
                self.assertNotIn(path, reads)
            self.assertEqual(antigravity_grants(account, THEIRS, server)[1], data / "brain" / THEIRS)

    def test_an_id_that_is_not_a_conversation_id_grants_nothing(self):
        from nexus_rpc.project_tools import antigravity_grants
        with tempfile.TemporaryDirectory() as tmp:
            server, account, data = _antigravity(tmp)
            for bad in (None, "", ".", "..", f"../brain/{THEIRS}", f"{MINE}/..", f"{MINE}/../{THEIRS}", "/",
                        MINE.upper(), MINE + "\n", "brain", 7):
                with self.subTest(bad=bad):
                    self.assertEqual(antigravity_grants(account, bad, server), [])

    def test_a_link_or_a_missing_directory_is_never_granted(self):
        from nexus_rpc.project_tools import antigravity_grants
        with tempfile.TemporaryDirectory() as tmp:
            server, account, data = _antigravity(tmp)
            # A conversation directory that is a link to another's (or to the account) would point the grant there.
            linked = "11111111-2222-4333-8444-555566667777"
            (data / "brain" / linked).symlink_to(data / "brain" / THEIRS)
            self.assertEqual(antigravity_grants(account, linked, server), [data / "mcp/nexus_project"])
            # Not made yet by agy: nothing, and the next call looks again.
            self.assertEqual(antigravity_grants(account, "22222222-2222-4333-8444-555566667777", server),
                             [data / "mcp/nexus_project"])
            # The schemas' directory as a link: not read.
            (data / "mcp/nexus_project").rename(data / "mcp/elsewhere")
            (data / "mcp/nexus_project").symlink_to(data)
            self.assertEqual(antigravity_grants(account, MINE, server), [data / "brain" / MINE])

    def test_data_outside_the_servers_harness_directory_grants_nothing(self):
        from nexus_rpc.project_tools import antigravity_grants
        with tempfile.TemporaryDirectory() as tmp:
            server, account, data = _antigravity(tmp)
            # The person's own ~/.gemini, as an account directory: never.
            (server / ".gemini/antigravity-cli/brain" / MINE).mkdir(parents=True)
            self.assertEqual(antigravity_grants(server, MINE, server), [])
            # An account whose .gemini links out of the harness directory: never.
            other = server / ".nexus/server/harness/antigravity/other"
            other.mkdir()
            (other / ".gemini").symlink_to(server / ".gemini")
            self.assertEqual(antigravity_grants(other, MINE, server), [])

    def test_the_shell_gets_the_grants_of_the_conversation_named_at_the_call(self):
        from nexus_rpc.project_tools import conversation_setup
        with tempfile.TemporaryDirectory() as tmp:
            server, account, data = _antigravity(tmp)
            setup = {"path": "/usr/bin", "reads": [Path("/sdk")], "env": {}, "writes": [Path("/grant")]}
            current = {"id": None}
            with mock.patch.object(Path, "home", return_value=server):
                # No conversation yet (the harness has not begun it), or another harness: the setup as it is.
                self.assertIs(conversation_setup(setup, account, lambda: current["id"]), setup)
                self.assertIs(conversation_setup(setup, account, None), setup)
                current["id"] = MINE
                argv, _ = shell_command("/wall", "/root", "/scratch", "cat x",
                                        conversation_setup(setup, account, lambda: current["id"]))
            reads = [argv[i + 1] for i, a in enumerate(argv) if a == "--read"]
            writes = [argv[i + 1] for i, a in enumerate(argv) if a == "--write"]
            self.assertEqual(reads, ["/sdk", str(data / "mcp/nexus_project"), str(data / "brain" / MINE)])
            self.assertEqual(writes, ["/root", "/scratch", "/grant"])
            self.assertEqual(setup["reads"], [Path("/sdk")])

    def test_the_driver_names_the_conversation_for_antigravity_only(self):
        import inspect
        from nexus_rpc import driver
        source = inspect.getsource(driver.Turn.run)
        self.assertIn('conversation=(lambda: self.args.resume) if self.harness == "antigravity" and project else None',
                      source)


class AntigravityGrantsInTheWall(unittest.IsolatedAsyncioTestCase):
    async def test_the_wall_reads_this_conversations_directory_writes_none_and_reaches_no_other(self):
        import asyncio
        from nexus_rpc.project_tools import antigravity_grants, shell

        wall = _wall()
        with tempfile.TemporaryDirectory() as tmp:
            server, account, data = _antigravity(tmp)
            root, scratch = server / "project", server / "scratch"
            root.mkdir()
            scratch.mkdir()
            setup = {"path": SYSTEM_PATH, "reads": antigravity_grants(account, MINE, server), "env": {}}
            mine = data / "brain" / MINE
            ok = await asyncio.wait_for(shell(wall, root, scratch, f"cat {mine}/.system_generated/steps/7/output.txt "
                                              f"{data}/mcp/nexus_project/project_shell.json",
                                              setup), 60)
            self.assertFalse(ok["isError"], ok)
            self.assertIn("overflow", ok["content"][0]["text"])
            for command in (f"cat {data}/brain/{THEIRS}/secret.txt", f"ls {data}/brain", f"cat {data}/antigravity-oauth-token",
                            f"echo x > {data}/mcp/nexus_project/project_shell.json", f"echo w > {mine}/note",
                            f"echo x > {mine}/.system_generated/steps/7/output.txt",
                            f"ln -s {data}/antigravity-oauth-token {mine}/link"):
                with self.subTest(command=command):
                    refused = await asyncio.wait_for(shell(wall, root, scratch, command, setup), 60)
                    self.assertTrue(refused["isError"], refused)
            self.assertEqual((data / "mcp/nexus_project/project_shell.json").read_text(), "{}\n")
            # The conversation's directory is read only: agy writes its own files there, the AI's shell never.
            self.assertFalse((mine / "note").exists())
            self.assertFalse((mine / "link").is_symlink())
            self.assertEqual((mine / ".system_generated/steps/7/output.txt").read_text(), "overflow\n")


def _not_in_tmp():
    """A temporary tree outside /tmp, which the wall writes: on macOS the login's own temporary directory."""
    from nexus_rpc.codex_account import user_temp_dir
    return tempfile.TemporaryDirectory(dir=user_temp_dir())


class OwnMemoryInTheWall(unittest.IsolatedAsyncioTestCase):
    async def test_the_shell_writes_its_own_memory_and_no_other_ais_or_the_rest_of_nexus(self):
        # Johnny, 2026-12-02: memory notes could not be updated from the project shell ("Operation not permitted").
        # The AI's own memory directory (--memory-dir) is written; another AI's, its parent, the harness's own state
        # beside the sign-in and the home directory are not.
        import asyncio
        from nexus_rpc.memory import open_memory_dir
        from nexus_rpc.project_tools import shell, with_memory

        wall = _wall()
        with _not_in_tmp() as tmp:
            home = Path(tmp).resolve() / "home"
            ais = home / ".nexus/server/ais"
            theirs = ais / "emma/memory"
            theirs.mkdir(parents=True)
            (theirs / "MEMORY.md").write_text("emma's\n")
            harness = home / ".nexus/server/harness/grok/grok-main/.grok/memory-v2"
            harness.mkdir(parents=True)
            root, scratch = Path(tmp).resolve() / "project", Path(tmp).resolve() / "scratch"
            root.mkdir()
            scratch.mkdir()
            mine = open_memory_dir(str(ais / "johnny/memory"), str(home))
            self.assertTrue(mine.is_dir())
            setup = with_memory({"path": SYSTEM_PATH, "reads": [], "env": {}}, mine)
            ok = await asyncio.wait_for(shell(wall, root, scratch, f"printf 'note\\n' > {mine}/MEMORY.md && "
                                              f"mkdir -p {mine}/topics && mv {mine}/MEMORY.md {mine}/topics/a.md && "
                                              f"cat {mine}/topics/a.md", setup), 60)
            self.assertFalse(ok["isError"], ok)
            self.assertEqual((mine / "topics/a.md").read_text(), "note\n")
            for command in (f"echo x > {theirs}/MEMORY.md", f"cat {theirs}/MEMORY.md", f"ls {ais}",
                            f"echo x > {ais}/johnny/beside", f"echo x > {harness}/note", f"echo x > {home}/note",
                            f"ln -s {theirs}/MEMORY.md {mine}/link && cat {mine}/link"):
                with self.subTest(command=command):
                    refused = await asyncio.wait_for(shell(wall, root, scratch, command, setup), 60)
                    self.assertTrue(refused["isError"], refused)
                    self.assertIn("Operation not permitted", refused["content"][0]["text"])
            self.assertEqual((theirs / "MEMORY.md").read_text(), "emma's\n")
            for path in (ais / "johnny/beside", harness / "note", home / "note"):
                self.assertFalse(path.exists(), path)
            # Without the grant (the build before), the same write is refused.
            before = await asyncio.wait_for(shell(wall, root, scratch, f"echo x > {mine}/MEMORY.md",
                                                  {"path": SYSTEM_PATH, "reads": [], "env": {}}), 60)
            self.assertTrue(before["isError"], before)


class OwnMemoryDirectory(unittest.TestCase):
    def test_nexus_own_place_is_made_and_anything_else_must_exist_and_stay_off_the_floors(self):
        from nexus_rpc.memory import MemoryRefused, open_memory_dir
        with _not_in_tmp() as tmp:
            home = Path(tmp).resolve() / "home"
            home.mkdir()
            own = home / ".nexus/server/ais/johnny/memory"
            self.assertEqual(open_memory_dir(str(own), str(home), make=False), own)
            self.assertFalse(own.exists())     # a check makes nothing
            self.assertEqual(open_memory_dir(str(own), str(home)), own)
            self.assertEqual(own.stat().st_mode & 0o777, 0o700)
            named = Path(tmp).resolve() / "johnny-memory"
            with self.assertRaisesRegex(MemoryRefused, "does not exist"):
                open_memory_dir(str(named), str(home))
            named.mkdir()
            self.assertEqual(open_memory_dir(str(named), str(home)), named)
            (home / ".ssh").mkdir()
            (home / ".nexus/server/harness/grok").mkdir(parents=True)
            for bad in ("/", str(home), str(home.parent), str(home / ".ssh"), str(home / ".nexus/server/harness/grok"),
                        str(home / ".nexus/server/ais/johnny"), "relative/memory"):
                with self.subTest(bad=bad), self.assertRaises(MemoryRefused):
                    open_memory_dir(bad, str(home))
            # A link out of the floors is refused by where it leads.
            link = Path(tmp).resolve() / "link"
            link.symlink_to(home / ".ssh")
            with self.assertRaisesRegex(MemoryRefused, "~/.ssh"):
                open_memory_dir(str(link), str(home))
            with self.assertRaisesRegex(MemoryRefused, "kept-out"):
                open_memory_dir(str(named), str(home), keep_out=[str(Path(tmp).resolve())])

    def test_the_driver_takes_memory_dir_and_gives_it_to_the_shell_and_codex(self):
        import inspect
        from nexus_rpc import driver
        run, main = inspect.getsource(driver.Turn.run), inspect.getsource(driver.main)
        self.assertIn('memory=getattr(self, "memory_dir", None) if project else None', run)
        self.assertIn('options["memory_dir"] = self.memory_dir', run)
        self.assertIn('parser.add_argument("--memory-dir")', main)
        self.assertIn("open_memory_dir(args.memory_dir, make=not args.check, keep_out=args.keep_out)", main)

    def test_with_memory_adds_the_one_directory_to_the_writes(self):
        from nexus_rpc.project_tools import with_memory
        setup = {"path": "/usr/bin", "reads": [], "env": {}, "writes": [Path("/g")]}
        self.assertIs(with_memory(setup, None), setup)
        argv, _ = shell_command("/wall", "/root", "/scratch", "true", with_memory(setup, Path("/m")))
        self.assertEqual(argv[argv.index("/g") + 1:argv.index("/g") + 3], ["--write", "/m"])


class SshStandIns(unittest.TestCase):
    def test_ssh_scp_and_sftp_name_nexus_ssh_and_never_run_ssh(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp).resolve()
            ssh_stand_ins(folder)
            for program, action in (("ssh", "action run"), ("scp", "action copy_to"), ("sftp", "action copy_from")):
                script = (folder / program).read_text()
                self.assertTrue(script.startswith("#!/bin/sh\n"), program)
                self.assertTrue(os.access(folder / program, os.X_OK), program)
                self.assertIn("nexus_ssh", script)
                self.assertIn(action, script)
                self.assertIn("git pull and git push to GitHub work here", script)
                self.assertTrue(script.rstrip().endswith("exit 255"), program)
                self.assertNotIn("/usr/bin/", script)
            self.assertEqual(sorted(os.listdir(folder)), ["scp", "sftp", "ssh"])


class ProjectTests(unittest.TestCase):
    def test_only_the_registered_session_and_tool_get_one_time_permission(self):
        args = {"ServerName": "nexus_project", "ToolName": COMMAND, "Arguments": {"command": "pwd"}}
        call = {"name": "call_mcp_tool", "args": args, "rawInput": args.copy()}
        params = {"sessionId": "one", "toolCall": call, "options": [
            {"kind": "allow_always", "optionId": "always"}, {"kind": "allow_once", "optionId": "once"}]}
        self.assertEqual(permission(params, "one", {COMMAND}), {"outcome": "selected", "optionId": "once"})
        for session, tools in (("two", {COMMAND}), (None, {COMMAND}), ("one", set())):
            self.assertEqual(permission(params, session, tools), {"outcome": "cancelled"})
        call["rawInput"] = {"ServerName": "different"}
        self.assertEqual(permission(params, "one", {COMMAND}), {"outcome": "cancelled"})

        call["name"] = "mcp_nexus_project_project_shell"
        self.assertEqual(permission(params, "one", {COMMAND})["optionId"], "once")
        self.assertEqual(permission(params, "two", {COMMAND}), {"outcome": "cancelled"})
        call["name"] = "mcp_other_project_shell"
        self.assertEqual(permission(params, "one", {COMMAND}), {"outcome": "cancelled"})

    def test_overlapping_keep_out_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            self.assertEqual(workspace_root(str(root), []), root)
            for excluded in (root, root.parent, root / "private"):
                with self.assertRaises(ValueError):
                    workspace_root(str(root), [excluded])


class StringArguments(unittest.TestCase):
    """Rough edge 26 (Emma, 2026-12-08): Antigravity's nexus-worker sub-agents call the project tools through
    call_mcp_tool and often give its Arguments as a JSON string. A string that parses to an object is that object; any
    other value is left for the tool's own validation to refuse."""

    def test_a_json_string_of_an_object_is_the_object_and_nothing_else_changes(self):
        import json
        from nexus_rpc.project_tools import object_arguments

        args = {"command": "hostname", "timeoutSeconds": 30}
        call = {"jsonrpc": "2.0", "id": 4, "method": "tools/call",
                "params": {"name": "project_shell", "arguments": json.dumps(args)}}
        self.assertEqual(object_arguments(call)["params"], {"name": "project_shell", "arguments": args})
        self.assertEqual(object_arguments(call)["id"], 4)
        # Only an object: a string of a list, a number, a string or null, and one that is no JSON, stay strings.
        for said in ("[1, 2]", "3", '"x"', "null", "{not json", "", "hostname"):
            same = {**call, "params": {"name": "project_shell", "arguments": said}}
            self.assertEqual(object_arguments(same), same, said)
        # An object stays as it is, and so do calls with no arguments and other methods.
        for same in ({**call, "params": {"name": "project_shell", "arguments": args}},
                     {**call, "params": {"name": "project_shell"}},
                     {"jsonrpc": "2.0", "id": 5, "method": "tools/list", "params": {"arguments": json.dumps(args)}}):
            self.assertEqual(object_arguments(same), same)


class NativeBus(unittest.IsolatedAsyncioTestCase):
    async def test_a_native_send_takes_every_recipient_its_schema_names(self):
        # The driver's own check (Turn.send_mail) takes the recipients the tool's schema names: an AI of this Nexus,
        # also as nexus/<name>, and an AI outside Nexus, names through 128 bytes; the server decides which it is.
        import re
        from nexus_rpc import bus_tool
        from nexus_rpc.driver import Turn

        sent = []

        class Fake:
            async def mail_request(self, kind, args, result):
                sent.append((kind, args))
                return result("receipt")

        message = {"to": "rowan", "subject": "Review", "body": "Ready?"}
        for to in ("rowan", "nexus/rowan", "a" * 128, "nexus/" + "a" * 128, "Emma.G_2-x"):
            sent.clear()
            answer = await Turn.send_mail(Fake(), {**message, "to": to})
            self.assertFalse(answer["isError"], to)
            self.assertEqual(sent, [("bus-send", {**message, "to": to})])
            self.assertIsNotNone(re.fullmatch(bus_tool.NATIVE_SCHEMA["properties"]["to"]["pattern"], to), to)
        for bad in ({"to": "a/b"}, {"to": "nexus/"}, {"to": "nexus/a/b"}, {"to": "/rowan"}, {"to": "rowan/"},
                    {"to": "a" * 129}, {"to": "-rowan"}, {"to": ""}, {"to": 3}, {"reply_to": "1796003958742-0"},
                    {"subject": "two\nlines"}, {"subject": "tab\there"}, {"subject": "c1\x85"}, {"subject": "ls x"},
                    {"subject": " "}, {"subject": "x" * 4097}, {"body": None}, {"extra": "x"}):
            sent.clear()
            answer = await Turn.send_mail(Fake(), {**message, **bad})
            self.assertTrue(answer["isError"], bad)
            self.assertEqual(sent, [])
        native = {**message, "reply_to": "nx-2-" + "a" * 32}
        sent.clear()
        self.assertFalse((await Turn.send_mail(Fake(), native))["isError"])
        self.assertEqual(sent, [("bus-send", native)])

    async def test_conversation_mcp_lists_only_its_mail_tool_and_returns_the_receipt(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import project_tools

        calls = []

        async def send(args):
            calls.append(args)
            return {"content": [{"type": "text", "text": "receipt"}]}

        with tempfile.TemporaryDirectory() as tmp:
            async with project_tools(Path(tmp), None, [], native_send=send) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))

                async def request(method, params):
                    writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": params}).encode() + b"\n")
                    await writer.drain()
                    return json.loads(await asyncio.wait_for(reader.readline(), 3))

                try:
                    init = await request("initialize", {"protocolVersion": "2025-03-26"})
                    self.assertIn("tools", init["result"]["capabilities"])
                    tools = (await request("tools/list", {}))["result"]["tools"]
                    self.assertEqual([tool["name"] for tool in tools], ["nexus_bus_send"])
                    args = {"to": "emma", "subject": "Review", "body": "Ready?"}
                    answer = await request("tools/call", {"name": "nexus_bus_send", "arguments": args})
                    self.assertEqual(answer["result"]["content"][0]["text"], "receipt")
                    self.assertEqual(calls, [args])
                    # Arguments given as a JSON string of an object (an Antigravity sub-agent's call_mcp_tool) are that
                    # object (object_arguments; rough edge 26).
                    answer = await request("tools/call", {"name": "nexus_bus_send", "arguments": json.dumps(args)})
                    self.assertEqual(answer["result"]["content"][0]["text"], "receipt")
                    self.assertEqual(calls, [args, args])
                finally:
                    writer.close()
                    await writer.wait_closed()
            self.assertFalse(socket.exists())

    async def test_a_reply_to_a_bus_message_goes_back_over_the_bus_or_keeps_its_id(self):
        import asyncio
        import json
        from unittest import mock
        from nexus_rpc import bus_tool
        from nexus_rpc.project_tools import project_tools

        calls, bus = [], []

        async def send(args):
            calls.append(args)
            return {"content": [{"type": "text", "text": "receipt"}]}

        def over_bus(grant, args):
            bus.append((grant, args))
            return "rowan 1796003958800-0"

        native = "nx-2-" + "a" * 32
        for sender in ("stella@127.0.0.1:6379", None):
            calls.clear()
            bus.clear()
            with tempfile.TemporaryDirectory() as tmp, mock.patch.object(bus_tool, "send", over_bus):
                async with project_tools(Path(tmp), None, [], sender, native_send=send) as (_, socket):
                    reader, writer = await asyncio.open_unix_connection(str(socket))

                    async def call(args):
                        writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
                                                 "params": {"name": "nexus_bus_send", "arguments": args}}).encode() + b"\n")
                        await writer.drain()
                        return json.loads(await asyncio.wait_for(reader.readline(), 3))

                    try:
                        reply = {"to": "rowan", "subject": "Re: check", "body": "All pass.", "reply_to": "1796003958742-0"}
                        answer = await call(reply)
                        self.assertNotIn("isError", answer["result"])
                        if sender:
                            self.assertEqual(bus, [(sender, reply)])
                            self.assertEqual(calls, [])
                            self.assertEqual(answer["result"]["content"][0]["text"], "rowan 1796003958800-0")
                        else:
                            self.assertEqual(bus, [])
                            self.assertEqual(calls, [{"to": "rowan", "subject": "Re: check",
                                                      "body": "In reply to message bus id 1796003958742-0\n\nAll pass."}])
                        calls.clear()
                        bus.clear()
                        mine = {"to": "emma", "subject": "Re", "body": "Yes.", "reply_to": native}
                        await call(mine)
                        self.assertEqual((calls, bus), ([mine], []))
                    finally:
                        writer.close()
                        await writer.wait_closed()

    def test_the_native_schema_takes_nexus_and_outside_recipients(self):
        import re
        from nexus_rpc import bus_tool
        pattern = bus_tool.NATIVE_SCHEMA["properties"]["to"]["pattern"]
        for ok in ("rowan", "nexus/rowan", "a" * 128, "nexus/" + "a" * 128):
            self.assertIsNotNone(re.fullmatch(pattern, ok), ok)
        for bad in ("a/b", "nexus/", "nexus/a/b", "/rowan", "rowan/", "a" * 129, "-rowan", ""):
            self.assertIsNone(re.fullmatch(pattern, bad), bad)
        self.assertIn("an AI outside nexus in your message bus roster", bus_tool.NATIVE_TOOL["description"])
        # The tool that sends as a granted bus name keeps the plain names.
        self.assertIsNone(re.fullmatch(bus_tool.SCHEMA["properties"]["to"]["pattern"], "nexus/rowan"))

    def test_a_bus_subject_is_one_line_in_both_send_tools(self):
        # A subject with a control character in it would start a line of the prompt it reaches an AI in
        # (src/sync/bus_envelope.h, audit BUS-1): both send tools refuse it, the one that sends as a granted bus name
        # before it runs anything (run is replaced, so a missing check runs nothing here either).
        from unittest import mock
        from nexus_rpc import bus_tool
        message = {"to": "rowan", "subject": "Review", "body": "Ready?"}
        for subject in ("Review", "Re: the build — ok", "x" * 4096):
            self.assertTrue(bus_tool.one_line(subject) and bus_tool.native_message({**message, "subject": subject}))
        with mock.patch.object(bus_tool.subprocess, "run", side_effect=AssertionError("nova-bus ran")):
            for subject in ("two\nlines", "a\rb", "tab\there", "bell\x07", "del\x7f", "c1\x85", "ls x", "ps x"):
                self.assertFalse(bus_tool.native_message({**message, "subject": subject}), repr(subject))
                with self.assertRaises(ValueError, msg=repr(subject)):
                    bus_tool.send("ada@127.0.0.1:6379", {**message, "subject": subject})

    def test_the_native_schema_accepts_both_id_forms(self):
        import re
        from nexus_rpc import bus_tool
        pattern = bus_tool.NATIVE_SCHEMA["properties"]["reply_to"]["pattern"]
        for ok in ("1796003830024-0", "nx-2-" + "f" * 32):
            self.assertIsNotNone(re.fullmatch(pattern, ok), ok)
        for bad in ("", "1796003830024", "nx-0-" + "f" * 32, "-0", "a-1"):
            self.assertIsNone(re.fullmatch(pattern, bad), bad)

    def test_transient_bus_send_failures_report_transient_causes_not_missing_config(self):
        import subprocess
        from unittest import mock
        from nexus_rpc import bus_tool

        args = {"to": "outside", "subject": "Check", "body": "Hi"}
        req = {"method": "tools/call", "params": {"name": bus_tool.TOOL, "arguments": args}}
        with mock.patch.object(bus_tool.subprocess, "run", side_effect=subprocess.TimeoutExpired(["nova-bus"], 15)):
            ans = bus_tool.respond("ada@127.0.0.1:6379", req)
            self.assertTrue(ans["isError"])
            self.assertIn("timed out", ans["content"][0]["text"])
            self.assertNotIn("Check the recipient", ans["content"][0]["text"])
        err = subprocess.CalledProcessError(1, ["nova-bus"], stderr="token=secret\nnova-bus send: redis connection refused\n")
        with mock.patch.object(bus_tool.subprocess, "run", side_effect=err):
            ans = bus_tool.respond("ada@127.0.0.1:6379", req)
            self.assertTrue(ans["isError"])
            self.assertIn("nova-bus send: redis connection refused", ans["content"][0]["text"])
            self.assertNotIn("secret", ans["content"][0]["text"])
        err_plain = subprocess.CalledProcessError(2, ["nova-bus"], stderr="internal trace\n")
        with mock.patch.object(bus_tool.subprocess, "run", side_effect=err_plain):
            ans = bus_tool.respond("ada@127.0.0.1:6379", req)
            self.assertTrue(ans["isError"])
            self.assertIn("transient failure", ans["content"][0]["text"])

class Roadmap(unittest.IsolatedAsyncioTestCase):
    async def test_roadmap_without_project_or_bus_grant(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import project_tools

        with tempfile.TemporaryDirectory() as home:
            async with project_tools(Path(home), None, [], roadmap=built("NEXUS_TEST_ROADMAP", "nexus-roadmap", "tools/roadmap")) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))
                try:
                    async def request(method, params):
                        writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                                                 "params": params}).encode() + bytes([10]))
                        await writer.drain()
                        return json.loads(await reader.readline())["result"]
                    tools = (await request("tools/list", {}))["tools"]
                    self.assertEqual([tool["name"] for tool in tools], ["nexus_roadmap"])
                    result = await request("tools/call", {"name": "nexus_roadmap", "arguments": {"action": "example"}})
                    self.assertFalse(result["isError"])
                    self.assertIn(":task", result["content"][0]["text"])
                finally:
                    writer.close()
                    await writer.wait_closed()


    def test_roadmap_paths_go_to_the_helper_with_the_project_as_its_root(self):
        # Rowan, 2026-12-02: whole contents as arguments were impractical (335 KB data, 61 KB page). The project is the
        # helper's context, from the driver; the paths are the AI's, read under it (tools/roadmap paths.go).
        import subprocess
        from nexus_rpc import roadmap_tool, tool_helper
        props = roadmap_tool.TOOL["inputSchema"]["properties"]
        self.assertTrue({"dataPath", "pagePath", "data", "page"} <= props.keys())
        ok = subprocess.CompletedProcess([], 0, b"OK: wrote ROADMAP.md (3 bytes)\n", b"")
        args = {"action": "render", "dataPath": "docs/roadmap.sexp", "pagePath": "ROADMAP.md"}
        with mock.patch.object(tool_helper.subprocess, "run", return_value=ok) as run, mock.patch.object(tool_helper.sys, "stderr"):
            roadmap_tool.call("/srv/nexus-roadmap", args, "/work/project")
        self.assertEqual(run.call_args.args[0], ["/srv/nexus-roadmap", "mcp-call", "/work/project"])
        with mock.patch.object(tool_helper.subprocess, "run", return_value=ok) as run, mock.patch.object(tool_helper.sys, "stderr"):
            roadmap_tool.call("/srv/nexus-roadmap", {"action": "example"})
        self.assertEqual(run.call_args.args[0], ["/srv/nexus-roadmap", "mcp-call"])


class HelperLog(unittest.TestCase):
    def test_each_helper_call_logs_its_action_and_exit_never_an_argument(self):
        import io
        import subprocess
        from nexus_rpc import tool_helper
        for code, out, err in ((0, b"done", b""), (3, b"", b"REFUSED reason=x")):
            with self.subTest(code=code):
                ran = subprocess.CompletedProcess([], code, out, err)
                log = io.StringIO()
                with mock.patch.object(tool_helper.subprocess, "run", return_value=ran) as run, \
                        mock.patch.object(tool_helper.sys, "stderr", log):
                    result = tool_helper.call("/srv/nexus-secrets", {"action": "exec", "name": "hunter2-job"}, "/ctx", tool="nexus_secrets")
                self.assertEqual(run.call_args.args[0], ["/srv/nexus-secrets", "mcp-call", "/ctx"])
                self.assertEqual(run.call_args.kwargs["input"], b'{"action":"exec","name":"hunter2-job"}')
                self.assertEqual(log.getvalue(), f"nexus-mcp: nexus-secrets exec exit {code}\n")
                self.assertEqual(result, {"isError": bool(code), "content": [{"type": "text",
                                          "text": "REFUSED reason=x" if code else "done"}]})
        self.assertEqual(tool_helper.log_line("/x/h", {"action": "rm -rf /; $(x)"}, 1), "nexus-mcp: h - exit 1")

    def test_secrets_exec_maps_its_arguments_and_session_directory_and_waits_for_the_command(self):
        import subprocess
        from nexus_rpc import tool_helper, vault_tool
        props = vault_tool.TOOL["inputSchema"]["properties"]
        self.assertEqual({"only", "command", "cwd", "timeoutSeconds"} - props.keys(), set())
        failed = subprocess.CompletedProcess([], 1, b"", b"SECRETS EXEC STARTING as=s keys=1 cmd=git\nfatal\nSECRETS EXEC EXIT 3")
        with mock.patch.object(tool_helper.subprocess, "run", return_value=failed) as run, \
                mock.patch.object(tool_helper.sys, "stderr"):
            args = {"action": "exec", "only": ["GH_TOKEN"], "command": ["git", "push"]}
            result = vault_tool.call(("/srv/nexus-secrets", "/srv/vault/ai/acct", "/work/project"), args)
        self.assertEqual(run.call_args.args[0], ["/srv/nexus-secrets", "mcp-call", "/srv/vault/ai/acct", "/work/project"])
        self.assertEqual(run.call_args.kwargs["timeout"], 615)
        self.assertEqual(run.call_args.kwargs["env"], {})
        self.assertEqual(result, {"isError": True, "content": [{"type": "text", "text": failed.stderr.decode()}]})
        with mock.patch.object(tool_helper.subprocess, "run", return_value=failed) as run, \
                mock.patch.object(tool_helper.sys, "stderr"):
            vault_tool.call(("/srv/nexus-secrets", "/srv/vault/ai/acct"), {"action": "names"})
        self.assertEqual(run.call_args.kwargs["timeout"], 15)


class Registry(unittest.TestCase):
    def test_registry_is_nova_config_through_the_secrets_helper(self):
        import subprocess
        from nexus_rpc import registry_tool, tool_helper
        ok = subprocess.CompletedProcess([], 0, b"studio\n", b"")
        with mock.patch.object(tool_helper.subprocess, "run", return_value=ok) as run, mock.patch.object(tool_helper.sys, "stderr"):
            result = registry_tool.call(("/srv/nexus-secrets", "/srv/vault/ai/acct", "/work"), {"args": ["machine", "list"]})
        self.assertEqual(run.call_args.args[0], ["/srv/nexus-secrets", "mcp-call", "/srv/vault/ai/acct", "/work"])
        self.assertEqual(run.call_args.kwargs["input"], b'{"args":["machine","list"],"action":"registry"}')
        self.assertEqual(run.call_args.kwargs["timeout"], 615)
        self.assertEqual(result["content"][0]["text"], "studio\n")
        self.assertEqual(registry_tool.TOOL["inputSchema"]["required"], ["args"])


class Cairn(unittest.IsolatedAsyncioTestCase):
    async def test_notes_without_project_or_bus_grant(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import project_tools

        with tempfile.TemporaryDirectory() as home:
            async with project_tools(Path(home), None, [], cairn=(built("NEXUS_TEST_CAIRN", "nexus-cairn", "tools/cairn"), str(Path(home) / "notes"))) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))
                try:
                    async def request(method, params):
                        writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                                                 "params": params}).encode() + bytes([10]))
                        await writer.drain()
                        return json.loads(await reader.readline())["result"]
                    tools = (await request("tools/list", {}))["tools"]
                    self.assertEqual([tool["name"] for tool in tools], ["nexus_cairn"])
                    async def invoke(**args):
                        result = await request("tools/call", {"name": "nexus_cairn", "arguments": args})
                        self.assertFalse(result["isError"])
                        return result["content"][0]["text"]
                    words = "  Signal from a lantern.\n"
                    await invoke(action="append", entry="sample", text=words)
                    self.assertEqual(await invoke(action="receipt", entry="sample"), words)
                    self.assertIn("sample", await invoke(action="search", query="lantern"))
                finally:
                    writer.close()
                    await writer.wait_closed()

    def test_notes_come_home_to_the_ais_own_store(self):
        # docs/one-home.md: the session's name in the AI's own store and nexus's previous store follow the store.
        from nexus_rpc import cairn_tool
        helper = built("NEXUS_TEST_CAIRN", "nexus-cairn", "tools/cairn")
        with tempfile.TemporaryDirectory() as root:
            previous, own = str(Path(root) / "server" / "7"), str(Path(root) / "home" / "cairns")
            self.assertFalse(cairn_tool.call((helper, previous), {"action": "append", "entry": "old", "text": "before"})["isError"])
            context = (helper, own, "nexus-7", previous)
            self.assertFalse(cairn_tool.call(context, {"action": "append", "entry": "new", "text": "at home"})["isError"])
            self.assertTrue((Path(own) / "entries" / "nexus-7" / "new.json").is_file())
            self.assertEqual(cairn_tool.call(context, {"action": "receipt", "entry": "old"})["content"][0]["text"], "before")
            self.assertIn("Copied 1", cairn_tool.call(context, {"action": "import"})["content"][0]["text"])


class Reserve(unittest.IsolatedAsyncioTestCase):
    async def test_reserve_without_project_or_bus_grant(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import project_tools

        with tempfile.TemporaryDirectory() as home:
            async with project_tools(Path(home), None, [], reserve=(built("NEXUS_TEST_RESERVE", "nexus-reserve", "tools/reserve"), str(Path(home) / "1"))) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))
                try:
                    async def request(method, params):
                        writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                                                 "params": params}).encode() + bytes([10]))
                        await writer.drain()
                        return json.loads(await reader.readline())["result"]
                    tools = (await request("tools/list", {}))["tools"]
                    self.assertEqual([tool["name"] for tool in tools], ["nexus_reserve"])
                    async def invoke(**args):
                        result = await request("tools/call", {"name": "nexus_reserve", "arguments": args})
                        self.assertFalse(result["isError"])
                        return result["content"][0]["text"]
                    hold = json.loads(await invoke(action="acquire", exclusive=True))
                    self.assertEqual(hold["state"], "held")
                    self.assertEqual(hold["available"], 0)
                    self.assertEqual(json.loads(await invoke(action="status"))["your_lease"], hold["your_lease"])
                    released = json.loads(await invoke(action="release", lease=hold["your_lease"]["lease"]))
                    self.assertEqual(released["available"], 1)
                finally:
                    writer.close()
                    await writer.wait_closed()


class OneConnection(unittest.IsolatedAsyncioTestCase):
    """One harness connection carries every call of the AI and of its sub-agents: a long call never holds the others
    (Emma, 2026-12-01: a sub-agent's 2.5 minute nexus_ssh build left the main session's project_shell and
    nexus_bus_send calls waiting until the harness gave up at 3 minutes). No socket: the connection is a stream fed
    here, and nothing here waits on time."""

    async def test_a_long_call_does_not_hold_the_next_call_on_the_same_connection(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import answer_each

        build_done = asyncio.Event()
        lines = []
        answered = asyncio.Condition()

        class Writer:
            def write(self, data):
                lines.append(json.loads(data))

            async def drain(self):
                async with answered:
                    answered.notify_all()

        async def respond(msg, send):
            if msg["params"]["name"] == "nexus_ssh":
                await build_done.wait()
                return {"jsonrpc": "2.0", "id": msg["id"], "result": "built"}
            return {"jsonrpc": "2.0", "id": msg["id"], "result": "quick"}

        reader = asyncio.StreamReader()
        for i, name in ((1, "nexus_ssh"), (2, "project_shell"), (3, "nexus_bus_send")):
            reader.feed_data(json.dumps({"jsonrpc": "2.0", "id": i, "method": "tools/call",
                                         "params": {"name": name}}).encode() + b"\n")
        serving = asyncio.create_task(answer_each(reader, Writer(), respond))
        try:
            async with answered:
                await asyncio.wait_for(answered.wait_for(lambda: len(lines) >= 2), 5)
            # Both short calls are answered while the build is still running.
            self.assertEqual([(m["id"], m["result"]) for m in lines], [(2, "quick"), (3, "quick")])
            build_done.set()
            async with answered:
                await asyncio.wait_for(answered.wait_for(lambda: len(lines) >= 3), 5)
            self.assertEqual(lines[2], {"jsonrpc": "2.0", "id": 1, "result": "built"})
            reader.feed_eof()
            await asyncio.wait_for(serving, 5)
        finally:
            serving.cancel()

    async def test_every_answer_goes_out_whole_and_a_failure_is_still_answered(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import answer_each

        lines = []
        writer = type("W", (), {"write": lambda self, d: lines.append(d), "drain": lambda self: asyncio.sleep(0)})()

        async def respond(msg, send):
            if msg["id"] == 1:
                raise RuntimeError("the tool broke")
            await send({"jsonrpc": "2.0", "method": "notifications/progress", "params": {"progress": 1}})
            return {"jsonrpc": "2.0", "id": msg["id"], "result": {}}

        reader = asyncio.StreamReader()
        reader.feed_data(b'{"jsonrpc": "2.0", "id": 1, "method": "tools/call"}\n'
                         b'{"jsonrpc": "2.0", "method": "notifications/cancelled"}\n'
                         b'{"jsonrpc": "2.0", "id": 2, "method": "ping"}\n')
        reader.feed_eof()
        await asyncio.wait_for(answer_each(reader, writer, respond), 5)
        messages = [json.loads(line) for line in lines]
        self.assertTrue(all(line.endswith(b"\n") and line.count(b"\n") == 1 for line in lines))
        self.assertIn({"jsonrpc": "2.0", "id": 2, "result": {}}, messages)
        broken = next(m for m in messages if m.get("id") == 1)
        self.assertEqual(broken["error"]["code"], -32603)
        self.assertIn("the tool broke", broken["error"]["message"])
        self.assertEqual(len(messages), 3)


class FailureCause(unittest.IsolatedAsyncioTestCase):
    """A tool that fails in a way respond catches is answered with the error and its cause, and the same line goes to
    the server's log (stderr), as answer_each says one it does not catch. Before, respond answered a bare "Project
    tool failed" or "Project tool timed out" and logged nothing. No socket: the connection is a reader and a writer
    given to the server's own handler."""

    async def call_failing(self, error):
        import asyncio
        import contextlib
        import io
        import json
        from nexus_rpc import project_tools as tools

        async def send(args):
            raise error

        handlers = []

        class Server:
            close = lambda self: None
            async def __aenter__(self):
                return self
            async def __aexit__(self, *exc):
                return False

        async def start_unix_server(handler, path, **kwargs):
            handlers.append(handler)
            return Server()

        lines = []
        writer = type("W", (), {"write": lambda self, d: lines.append(d), "drain": lambda self: asyncio.sleep(0),
                                "close": lambda self: None})()
        reader = asyncio.StreamReader()
        reader.feed_data(json.dumps({"jsonrpc": "2.0", "id": 7, "method": "tools/call", "params": {
            "name": "nexus_bus_send", "arguments": {"to": "emma", "subject": "s", "body": "b"}}}).encode() + b"\n")
        reader.feed_eof()
        log = io.StringIO()
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(tools.asyncio, "start_unix_server",
                                                                       start_unix_server), \
                contextlib.redirect_stderr(log):
            async with tools.project_tools(Path(tmp), None, [], native_send=send):
                await handlers[0](reader, writer)
        [reply] = [json.loads(line) for line in lines]
        return reply["error"], log.getvalue()

    async def test_a_failure_says_its_cause(self):
        error, log = await self.call_failing(OSError(28, "No space left on device"))
        self.assertEqual(error, {"code": -32603,
                                 "message": "Project tool failed: OSError: [Errno 28] No space left on device"})
        self.assertIn("nexus_project: tools/call failed: OSError: [Errno 28] No space left on device", log)

    async def test_a_timeout_says_its_cause(self):
        error, log = await self.call_failing(TimeoutError("the bus did not answer"))
        self.assertEqual(error, {"code": -32603, "message": "Project tool timed out: TimeoutError: the bus did not answer"})
        self.assertIn("nexus_project: tools/call timed out: TimeoutError: the bus did not answer", log)


class UnnamedRoom(unittest.IsolatedAsyncioTestCase):
    """A room made for a new conversation that no session id came to name (keep_room) is removed when the tools' context
    ends: a conversation that failed before its session id left one behind at every attempt. A named room, a resumed
    one, and every other room stay. No socket: the server's start is a stand-in."""

    async def run_context(self, home, resume=None, body=None):
        import asyncio
        from nexus_rpc import project_tools as tools

        class Server:
            close = lambda self: None
            async def __aenter__(self):
                return self
            async def __aexit__(self, *exc):
                return False

        async def start_unix_server(handler, path, **kwargs):
            return Server()

        with mock.patch.object(tools.asyncio, "start_unix_server", start_unix_server):
            async with tools.project_tools(home, None, [], resume=resume) as (room, _):
                if body:
                    body(room)
        return room

    async def test_a_room_never_named_is_removed_and_a_named_one_kept(self):
        from nexus_rpc.project_tools import keep_room
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            other = home / "room" / "project-other"
            other.mkdir(parents=True)

            def fail(room):
                raise RuntimeError("the harness failed before its session id")
            with self.assertRaises(RuntimeError):
                await self.run_context(home, body=fail)
            unnamed = await self.run_context(home)
            self.assertFalse(unnamed.exists())

            named = await self.run_context(home, body=lambda room: keep_room(room, "sid-1"))
            self.assertTrue(named.is_dir())
            resumed = await self.run_context(home, resume="sid-1")
            self.assertEqual(resumed, named)
            self.assertTrue(named.is_dir())
            self.assertEqual(sorted(p.name for p in (home / "room").iterdir() if not p.is_symlink()),
                             sorted([named.name, "project-other"]))


class LinesKept(unittest.IsolatedAsyncioTestCase):
    """A line nexus cannot take is answered with an error, and the connection stays up for the next call. Before
    2026-12-03 one request past the reader's limit (a large file written in one project_shell call), or one line
    that was not JSON, ended the connection and every nexus tool of the AI and its sub-agents with it."""

    async def test_a_line_too_long_or_not_json_is_answered_and_the_next_call_still_is(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import answer_each

        lines = []
        writer = type("W", (), {"write": lambda self, d: lines.append(json.loads(d)),
                                "drain": lambda self: asyncio.sleep(0)})()

        async def respond(msg, send):
            return {"jsonrpc": "2.0", "id": msg["id"], "result": {"name": msg["params"]["name"]}}

        reader = asyncio.StreamReader(limit=128)
        long = json.dumps({"jsonrpc": "2.0", "id": 7, "method": "tools/call",
                           "params": {"name": "project_shell", "arguments": {"command": "x" * 500}}})
        reader.feed_data(long.encode() + b"\n" + b"{not json\n" + b"[1, 2]\n" +
                         json.dumps({"jsonrpc": "2.0", "id": 8, "method": "tools/call",
                                     "params": {"name": "nexus_health"}}).encode() + b"\n")
        reader.feed_eof()
        await asyncio.wait_for(answer_each(reader, writer, respond), 5)
        self.assertEqual(lines[0]["id"], 7)
        self.assertEqual(lines[0]["error"]["code"], -32600)
        self.assertIn("longer than the 128 bytes", lines[0]["error"]["message"])
        self.assertEqual((lines[1]["id"], lines[1]["error"]["code"]), (None, -32700))
        self.assertEqual((lines[2]["id"], lines[2]["error"]["code"]), (None, -32600))
        self.assertEqual(lines[3], {"jsonrpc": "2.0", "id": 8, "result": {"name": "nexus_health"}})

    async def test_a_long_last_line_with_no_end_is_answered_too(self):
        import asyncio
        import json
        from nexus_rpc.project_tools import answer_each

        lines = []
        writer = type("W", (), {"write": lambda self, d: lines.append(json.loads(d)),
                                "drain": lambda self: asyncio.sleep(0)})()
        reader = asyncio.StreamReader(limit=64)
        reader.feed_data(b'{"jsonrpc": "2.0", "id": "a-1", "method": "tools/call", "params": ' + b"9" * 300)
        reader.feed_eof()
        await asyncio.wait_for(answer_each(reader, writer, lambda msg, send: None), 5)
        self.assertEqual([(m["id"], m["error"]["code"]) for m in lines], [("a-1", -32600)])


class ShellResult(unittest.IsolatedAsyncioTestCase):
    """What project_shell hands back. Johnny, 2026-12-02: "Every project_shell result starts with the WALL read line,
    and a long show is cut near 19.5KB, so the middle of the file I asked for is gone." The result starts with the
    command's own output, the wall's line comes after it, and a long output is cut by nexus at a marker that says which
    bytes were left out and how to read them, small enough that the harness never cuts it again unmarked."""

    WALL = "WALL read=/r write=/w net=open"

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(__import__("shutil").rmtree, self.tmp)
        # A stand-in for nexus-sandbox: its one WALL line on stderr before the command starts, then the command.
        self.wall = self.tmp / "wall"
        self.wall.write_text(f'#!/bin/sh\necho "{self.WALL}" >&2\nwhile [ "$1" != "--" ]; do shift; done\n'
                             'shift\nexec "$@"\n')
        self.wall.chmod(0o755)
        (self.tmp / "root").mkdir()
        (self.tmp / "scratch").mkdir()

    async def run_shell(self, command):
        from nexus_rpc.project_tools import shell
        result = await shell(self.wall, self.tmp / "root", self.tmp / "scratch", command)
        return result["content"][0]["text"]

    def wall_file(self, text):
        """The WALL line a failed result names, read from the file it names, which is in the AI's own tmp."""
        import re
        found = re.search(r"\[project_shell: the wall's grants \(its WALL line, (\d+) bytes\) are in (\S+): cat it\]\n$",
                          text)
        self.assertIsNotNone(found, text)
        path = Path(found.group(2))
        self.assertEqual(path.parent, self.tmp / "scratch")
        self.assertEqual(int(found.group(1)), len(path.read_text().rstrip()))
        return path.read_text()

    async def test_a_failure_puts_its_error_first_and_the_wall_line_in_a_file(self):
        # Aurora, 2026-12-08: "project_shell failures append a ~2 KB WALL read/write path dump, and results drop the
        # middle"; "the useful failure line first, bulk behind a reference". A failed call's result starts with its exit
        # status and the output's last lines, then the output as before, and names the file holding the WALL line in
        # one line where the line was.
        text = await self.run_shell("seq 1 40000; echo 'error: the build broke at step 9' >&2; exit 2")
        self.assertTrue(text.startswith("Exit 2\n[project_shell: the output's last lines]\n39994\n39995\n39996\n39997\n"
                                        "39998\n39999\n40000\nerror: the build broke at step 9\n"
                                        "[project_shell: the output from its start]\n1\n2\n"), text[:300])
        self.assertIn("were left out here", text)
        self.assertLess(len(text.encode()), 19000, len(text.encode()))
        self.assertNotIn(self.WALL, text)
        self.assertEqual(self.wall_file(text), f"{self.WALL}\n")
        # A short failure is its whole output: nothing repeated.
        text = await self.run_shell("echo 'no such file' >&2; exit 1")
        self.assertTrue(text.startswith("Exit 1\nno such file\n[project_shell: the wall's grants"), text)
        # A timeout: its own sentence first, as before, and the line in a file.
        from nexus_rpc.project_tools import shell

        class Fires:
            """The deadline passing as the command ends: no real time."""
            async def __aenter__(self):
                return self

            async def __aexit__(self, *_):
                raise TimeoutError
        result = await shell(self.wall, self.tmp / "root", self.tmp / "scratch", "echo so far", limit=lambda _s: Fires())
        text = result["content"][0]["text"]
        self.assertTrue(text.startswith("Timed out after"), text)
        self.assertIn("Its output so far:\nso far\n[project_shell: the wall's grants", text)
        self.assertEqual(self.wall_file(text), f"{self.WALL}\n")
        # A success keeps the line where it was.
        self.assertTrue((await self.run_shell("echo fine")).endswith(f"fine\n{self.WALL}\n"))

    def test_the_last_lines_of_a_failure(self):
        from nexus_rpc.project_tools import ShellOutput
        output = ShellOutput(walled=False)
        output.feed(b"".join(b"line %d\n" % i for i in range(1, 21)))
        self.assertEqual(output.last_lines(), "[project_shell: the output's last lines]\n" +
                         "".join(f"line {i}\n" for i in range(13, 21)) + "[project_shell: the output from its start]\n")
        # The whole output in as few lines: nothing to put first.
        output = ShellOutput(walled=False)
        output.feed(b"a\nb\n")
        self.assertEqual(output.last_lines(), "")
        # One long last line: its last LAST_BYTES bytes.
        output = ShellOutput(walled=False)
        output.feed(b"x" * 5000 + b"END\n")
        last = output.last_lines().split("\n")[1]
        self.assertEqual(len(last), ShellOutput.LAST_BYTES)
        self.assertTrue(last.endswith("END"))

    async def test_the_result_starts_with_the_commands_output_and_the_wall_line_follows(self):
        text = await self.run_shell("printf 'first\\n'")
        self.assertTrue(text.startswith("Exit 0\nfirst\n"), text)
        self.assertTrue(text.endswith(f"{self.WALL}\n"), text)
        self.assertEqual(text.count("WALL"), 1, text)

    async def test_a_long_output_is_cut_at_a_marker_naming_the_bytes_left_out_and_how_to_read_them(self):
        import re
        import subprocess
        whole = subprocess.run(["seq", "1", "40000"], capture_output=True, check=True).stdout
        text = await self.run_shell("seq 1 40000")
        # Under the harness's own cut (near 19.5 KB), so nothing past Nexus cuts the result again, unmarked.
        self.assertLess(len(text.encode()), 19000, len(text.encode()))
        self.assertTrue(text.startswith("Exit 0\n1\n2\n3\n"), text[:40])
        self.assertTrue(text.endswith(f"39999\n40000\n{self.WALL}\n"), text[-80:])
        found = re.search(rf"bytes (\d+)-(\d+) of {len(whole)} were left out here", text)
        self.assertIsNotNone(found, text)
        first, last = int(found.group(1)), int(found.group(2))
        self.assertIn(f"tail -c +{first} | head -c {last - first + 1}", text)
        # What was kept, and the range the marker names, are the whole output.
        body = text.encode()[len(b"Exit 0\n"):]
        head, rest = body.split(b"\n[", 1)
        tail = rest.split(b"]\n", 1)[1][:-len(f"{self.WALL}\n")]
        self.assertEqual(head + whole[first - 1:last] + tail, whole)

    async def test_the_wall_line_comes_once_a_session_and_again_with_a_refusal_or_a_new_grant(self):
        # Emma, 2026-12-02: "Print project_shell's 1,905-byte WALL read=... banner only once per session (or on Exit
        # 125 refusal)". The line is there to read a refused path or an open network off the result: so it comes with
        # the first call, with every refused one, and when the grants it names change; never again for nothing new.
        import inspect
        from nexus_rpc.project_tools import SESSION_BANNER, WallBanner, project_tools, shell

        banner = WallBanner()

        async def run(command, wall=None):
            result = await shell(wall or self.wall, self.tmp / "root", self.tmp / "scratch", command, banner=banner)
            return result["content"][0]["text"]

        first = await run("echo one")
        self.assertEqual(first, f"Exit 0\none\n{self.WALL}\n")
        for command in ("echo two", "echo three; exit 3", "printf 'no newline'"):
            with self.subTest(command=command):
                self.assertNotIn("WALL", await run(command))
        # Refused: the wall would not start (exit 125), or a path it does not grant, whatever the command's exit. A
        # failed call names the file that holds the line (test_a_failure_puts_its_error_first_and_the_wall_line_in_a_file).
        for command in ("echo 'SANDBOX REFUSED: cwd' >&2; exit 125",
                        "echo 'cat: /x: Operation not permitted'; exit 1",
                        "echo 'sh: /z: Permission denied' >&2; exit 2"):
            with self.subTest(command=command):
                text = await run(command)
                self.assertNotIn(self.WALL, text)
                self.assertEqual(self.wall_file(text), f"{self.WALL}\n")
        self.assertTrue((await run("echo 'ls: /y: Operation not permitted' >&2; echo done")).endswith(f"{self.WALL}\n"))
        self.assertNotIn("WALL", await run("echo quiet again"))
        # A grant that came (or went): the new line once, then quiet.
        other = self.tmp / "wall2"
        other.write_text(self.wall.read_text().replace(self.WALL, self.WALL + ",/brain/id"))
        other.chmod(0o755)
        self.assertTrue((await run("echo new", other)).endswith(f"{self.WALL},/brain/id\n"))
        self.assertNotIn("WALL", await run("echo new again", other))
        # A session's calls share one banner: the driver's, for every project_tools it enters.
        self.assertIs(inspect.signature(project_tools).parameters["banner"].default, SESSION_BANNER)
        # A shell with no banner (no session) always has the line.
        self.assertIn("WALL", await self.run_shell("echo x"))

    def test_the_wall_line_split_across_reads_and_a_shell_with_no_wall(self):
        from nexus_rpc.project_tools import ShellOutput
        output = ShellOutput(walled=True)
        for chunk in (b"WALL read=", b"/r net=open\nfir", b"st\n"):
            output.feed(chunk)
        self.assertEqual(output.text(), "first\nWALL read=/r net=open\n")
        # An admin's shell has no wall: a first line that says WALL is the command's own.
        output = ShellOutput(walled=False)
        output.feed(b"WALL is mine\n")
        self.assertEqual(output.text(), "WALL is mine\n")
        # A walled run whose first line is not the sandbox's (a malformed call's one line) keeps it in its place.
        output = ShellOutput(walled=True)
        output.feed(b"nova-sandbox: bad flag\n")
        self.assertEqual(output.text(), "nova-sandbox: bad flag\n")


class ProtectedFilesAndWalls(unittest.IsolatedAsyncioTestCase):
    async def test_protected_project_files_cannot_be_symlinked_or_modified_by_shell(self):
        from nexus_rpc import tool_helper
        from nexus_rpc.project_tools import shell

        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            root, scratch = base / "root", base / "scratch"
            root.mkdir()
            scratch.mkdir()
            wall = base / "wall"
            wall.write_text('#!/bin/sh\nwhile [ "$1" != "--" ]; do shift; done\nshift\nexec "$@"\n')
            wall.chmod(0o755)

            (root / ".git/hooks").mkdir(parents=True)
            hook = root / ".git/hooks/pre-commit"
            hook.write_text("orig\n")
            (root / ".mcp.json").write_text("{}\n")

            # Modifications attempted under non-darwin snapshot guard are refused and rolled back.
            for cmd, target, expected in (
                (f"echo evil > {hook}", hook, "orig\n"),
                ("echo evil > .mcp.json", root / ".mcp.json", "{}\n"),
                ("echo gitdir > .git/commondir", root / ".git/commondir", None),
                ("mkdir -p .claude && echo x > .claude/settings.json", root / ".claude", None),
            ):
                with self.subTest(cmd=cmd):
                    res = await shell(wall, root, scratch, cmd, platform="linux")
                    self.assertTrue(res["isError"], res)
                    self.assertIn("protected path", res["content"][0]["text"])
                    if expected is None:
                        self.assertFalse(target.exists(), target)
                    else:
                        self.assertEqual(target.read_text(), expected)

            # Symlinks at protected locations are refused before any command runs.
            (root / ".git/config").symlink_to("/etc/hosts")
            refused = await shell(wall, root, scratch, "echo hi", platform="linux")
            self.assertTrue(refused["isError"])
            self.assertIn("cannot be a symbolic link", refused["content"][0]["text"])

        with mock.patch.dict(os.environ, {"NEXUS_WALL_READ": "/r", "NEXUS_WALL_WRITE": "/w",
                                          "NEXUS_WALL_DENY": "/d", "TMPDIR": "/tmp/ai",
                                          "GH_TOKEN": "secret"}, clear=True):
            self.assertEqual(tool_helper.helper_env(), {
                "NEXUS_WALL_READ": "/r", "NEXUS_WALL_WRITE": "/w",
                "NEXUS_WALL_DENY": "/d", "TMPDIR": "/tmp/ai",
            })

    async def test_multi_path_tamper_restores_all_protected_paths(self):
        from nexus_rpc.project_tools import shell

        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            root, scratch = base / "root", base / "scratch"
            root.mkdir()
            scratch.mkdir()
            wall = base / "wall"
            wall.write_text('#!/bin/sh\nwhile [ "$1" != "--" ]; do shift; done\nshift\nexec "$@"\n')
            wall.chmod(0o755)

            (root / ".git/hooks").mkdir(parents=True)
            hook = root / ".git/hooks/pre-commit"
            cfg = root / ".git/config"
            mcp = root / ".mcp.json"
            hook.write_text("orig-hook\n")
            cfg.write_text("[core]\n")
            mcp.write_text("{}\n")

            res = await shell(
                wall, root, scratch,
                "echo evil-hook > .git/hooks/pre-commit && echo evil-cfg > .git/config && echo evil-mcp > .mcp.json",
                platform="linux",
            )
            self.assertTrue(res["isError"], res)
            self.assertIn("protected path", res["content"][0]["text"])
            self.assertEqual(hook.read_text(), "orig-hook\n")
            self.assertEqual(cfg.read_text(), "[core]\n")
            self.assertEqual(mcp.read_text(), "{}\n")

    async def test_git_symlink_swap_does_not_touch_external_target(self):
        from nexus_rpc.project_tools import shell

        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            root, scratch, external = base / "root", base / "scratch", base / "external"
            root.mkdir()
            scratch.mkdir()
            (external / "hooks").mkdir(parents=True)
            precious = external / "hooks/precious"
            ext_cfg = external / "config"
            precious.write_text("do-not-delete\n")
            ext_cfg.write_text("external-cfg\n")

            wall = base / "wall"
            wall.write_text('#!/bin/sh\nwhile [ "$1" != "--" ]; do shift; done\nshift\nexec "$@"\n')
            wall.chmod(0o755)

            (root / ".git/hooks").mkdir(parents=True)
            (root / ".git/hooks/pre-commit").write_text("orig-hook\n")
            (root / ".git/config").write_text("[core]\n")

            res = await shell(wall, root, scratch, f"rm -rf .git && ln -s {external} .git", platform="linux")
            self.assertTrue(res["isError"], res)
            self.assertIn("protected path", res["content"][0]["text"])
            # External target behind swapped .git symlink must be completely untouched.
            self.assertTrue(precious.exists(), "restore followed .git symlink and deleted external/hooks/precious")
            self.assertEqual(precious.read_text(), "do-not-delete\n")
            self.assertEqual(ext_cfg.read_text(), "external-cfg\n")
            self.assertFalse((external / "hooks/pre-commit").exists(), "restore wrote into external target")
