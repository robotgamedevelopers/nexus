"""Exercise the installed host through its CLI. Uses only a temporary profile."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


class PersonalPolicy(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.profile = Path(tmp.name) / "profile"
        shutil.copytree(Path(__file__).parent / "example", self.profile)
        self.command = [sys.executable, "-I", "-m", "nexus_policy"]
        # The launcher writes its nova-* stand-ins under the temporary directory: this test's own.
        self.tmp = Path(tmp.name) / "tmp"
        self.tmp.mkdir()
        before = os.environ.get("TMPDIR")
        os.environ["TMPDIR"] = str(self.tmp)
        self.addCleanup(lambda: os.environ.pop("TMPDIR") if before is None else os.environ.update(TMPDIR=before))
        # HOME in the test's own directory too: a driver publishes ai-info under HOME, and a runner's own HOME is read-only
        self.own_home = Path(tmp.name) / "login-home"
        self.own_home.mkdir()
        was = os.environ.get("HOME")
        os.environ["HOME"] = str(self.own_home)
        self.addCleanup(lambda: os.environ.pop("HOME") if was is None else os.environ.update(HOME=was))
        # The server's list of directories an AI writes (src/server/drivers.cpp wallEnv): this test's temporary one, so
        # where the system's temporary directory is (/tmp on Linux) decides no configured directory's case.
        writers = os.environ.get("NEXUS_AI_WRITERS")
        os.environ["NEXUS_AI_WRITERS"] = str(self.tmp)
        self.addCleanup(lambda: os.environ.pop("NEXUS_AI_WRITERS", None) if writers is None
                        else os.environ.update(NEXUS_AI_WRITERS=writers))

    def check(self, *extra):
        return subprocess.run([*self.command, "check", str(self.profile), "review", *extra],
                              text=True, capture_output=True)

    def write(self, source):
        (self.profile / "policy.star").write_text(source)

    def test_primary_harness_inherits_open_file_budget(self):
        import resource
        # Set the launcher to the small limit seen on Studio, leaving this test runner alone.
        launcher = ("import os,resource,sys;"
                    "s,h=resource.getrlimit(resource.RLIMIT_NOFILE);"
                    "resource.setrlimit(resource.RLIMIT_NOFILE,(min(256,s) if s>=0 else 256,h));"
                    "os.execv(sys.executable,sys.argv[1:])")
        probe = "import json,resource;print(json.dumps(resource.getrlimit(resource.RLIMIT_NOFILE)))"
        command = [sys.executable, "-c", launcher, *self.command, "primary-driver", "codex",
                   sys.executable, "-c", probe]
        soft, hard = json.loads(subprocess.check_output(command, text=True))
        inherited_hard = resource.getrlimit(resource.RLIMIT_NOFILE)[1]
        expected = 256 * 1024
        if inherited_hard != resource.RLIM_INFINITY:
            expected = min(expected, inherited_hard)
        if sys.platform == "darwin":
            expected = min(expected, int(subprocess.check_output(["/usr/sbin/sysctl", "-n", "kern.maxfilesperproc"])))
        self.assertEqual((soft, hard), (expected, inherited_hard))

    def test_primary_driver_starts_without_identity(self):
        home = self.profile.parent / "empty-home"
        home.mkdir()
        probe = self.profile.parent / "driver.py"
        probe.write_text("import json, os, sys\n"
                         "fd = int(sys.argv[-1])\n"
                         "with os.fdopen(fd, 'r') as context:\n"
                         "    print(json.dumps([sys.argv[1:-2], sys.argv[-2], context.read()]))\n")
        for harness in ("claude", "codex", "antigravity", "grok", "muse"):
            with self.subTest(harness=harness):
                command = [*self.command, "primary-driver", harness, sys.executable, str(probe)]
                args = ["--cwd", str(home), "--account", "selected", "--resume", "previous-session"]
                got = subprocess.check_output([*command, *args], cwd=home, env={**os.environ, "HOME": str(home)}, text=True)
                flags, mode, instructions = json.loads(got)
                self.assertEqual(flags, args + (["--limit", "cwd"] if harness in ("claude", "codex") else []))
                self.assertEqual(mode, "--primary-context-fd")
                self.assertIn("chatting with the user in nexus", instructions)
                self.assertNotRegex(instructions.lower(), "seed|github|new nexus ai|repository")
                self.assertEqual(list(home.iterdir()), [])
        rejected = subprocess.run([*command, "--startup-context-fd", "0"], capture_output=True, text=True)
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("launcher supplies", json.loads(rejected.stdout.splitlines()[1])["cause"])

    def test_every_session_is_steered_from_nova_commands_to_the_nexus_tools(self):
        root = self.profile.parent
        real = root / "real-bin"
        real.mkdir()
        for name in ("nova-bus", "nova-cairn", "nova-secrets", "nova-reserve"):
            (real / name).write_text("#!/bin/sh\necho real " + name + " \"$@\"\n")
            (real / name).chmod(0o755)
        probe = root / "driver.py"
        probe.write_text("import json, os, sys\n"
                         "print(json.dumps([dict(os.environ), os.fdopen(int(sys.argv[-1])).read()]))\n")
        env = {**os.environ, "PATH": f"{real}:/usr/bin:/bin"}
        for harness in ("claude", "codex", "antigravity", "grok", "muse"):
            with self.subTest(harness=harness):
                got = subprocess.check_output([*self.command, "primary-driver", harness, sys.executable, str(probe),
                                               "--cwd", str(root)], env=env, text=True)
                environ, instructions = json.loads(got)
                self.assertIn("use the nexus MCP tools, not the nova-* commands", instructions)
                for command, tool in (("nova-bus send", "nexus_bus_send"), ("nova-bus who", "nexus_bus_status"),
                                      ("nova-cairn", "nexus_cairn"), ("nova-roadmap", "nexus_roadmap"),
                                      ("nova-reserve set", "nexus_reserve"), ("nova-secrets exec", "nexus_secrets"), ("nova-config", "nexus_registry"),
                                      ("nova-sprint", "nexus_sprint")):
                    self.assertIn(f"`{command}` -> {tool}", instructions)
                here = environ["NEXUS_NOVA_STAND_INS"]
                self.assertEqual(environ["PATH"].split(":")[0], here)
                self.assertTrue(Path(here).is_relative_to(self.tmp.resolve()))
                self.assertEqual(environ["CLAUDE_ENV_FILE"], here + "/env.sh")
        # A steered command names its tool and does nothing; an unsteered verb and command reach the real one.
        def run(*argv):
            return subprocess.run(list(argv), env={"PATH": environ["PATH"]}, capture_output=True, text=True)
        for argv, tool in ((["nova-bus", "send", "--to", "x"], "nexus_bus_send"), (["nova-bus", "pending"], "nexus_bus_status"),
                           (["nova-cairn", "append", "--text", "x"], "nexus_cairn"),
                           (["nova-sprint", "take", "c1@1", "--as", "x"], "nexus_sprint"),
                           (["nova-reserve", "set", "--slots", "8"], "nexus_reserve")):
            steered = run(*argv)
            self.assertEqual(steered.returncode, 2)
            self.assertEqual(steered.stdout, "")
            self.assertEqual(steered.stderr, f"{argv[0]}: inside nexus use the {tool} MCP tool instead of this command\n")
        self.assertEqual(run("nova-bus", "hook", "--x").stdout, "real nova-bus hook --x\n")
        self.assertIn("nexus_secrets", run("nova-secrets", "exec", "--only", "X", "--", "true").stderr)
        self.assertEqual(run("nova-secrets", "names").stdout, "real nova-secrets names\n")
        # A test or a Makefile takes a slot with the real nova-reserve: run (named or not), status and help get through.
        for argv in (["run", "--slots", "8", "--", "make", "-j"], ["--wait", "5m", "--", "cargo", "test"], ["status"], ["help", "run"]):
            got = run("nova-reserve", *argv)
            self.assertEqual((got.returncode, got.stdout, got.stderr), (0, "real nova-reserve " + " ".join(argv) + "\n", ""))
        self.assertNotIn("`nova-reserve` ->", instructions)
        # Claude's shell sources the env file before each command, after the person's profile has set its PATH.
        sourced = subprocess.run(["/bin/sh", "-c", f". '{here}/env.sh'; nova-cairn open"],
                                 env={"PATH": f"{real}:/usr/bin:/bin"}, capture_output=True, text=True)
        self.assertIn("nexus_cairn", sourced.stderr)
        # The real command missing: one line, never the stand-in again.
        missing = subprocess.run(["nova-bus", "hook"], env={"PATH": f"{here}:/usr/bin:/bin"}, capture_output=True, text=True)
        self.assertEqual(missing.returncode, 127)

    def test_live_changes_and_explicit_settings(self):
        capture = self.profile.parent / "capture.py"
        capture.write_text("import json,sys\nprint(json.dumps(sys.argv[1:]))\n")
        def start():
            return json.loads(subprocess.check_output([
                *self.command, "driver", str(self.profile), "review", sys.executable, str(capture),
                "--model", "chosen", "--account", "work", "--limit", "cwd", "--cwd", "/tmp/a b",
                "--keep-out", "/tmp/keep", "--resume", "session"], text=True))
        original = ["--model", "chosen", "--account", "work", "--limit", "cwd", "--cwd", "/tmp/a b",
                    "--keep-out", "/tmp/keep", "--resume", "session"]
        self.assertEqual(start(), original)
        (self.profile / "config.json").write_text('{"ais":{"review":{"model":"other","effort":"high"}}}')
        self.assertEqual(start(), ["--effort", "high", *original])
        self.write('def driver_start(ctx, config):\n    return {"effort": "low" if ctx["resuming"] else "medium"}\n')
        self.assertEqual(start(), ["--effort", "low", *original])
        self.assertEqual(json.loads(self.check().stdout), {"effort": "medium"})

    def test_profile_names_from_before_ai_still_read_for_one_release(self):
        # What a profile said before nexus called its AIs "AI": context["friend"] and config "friends". The words
        # stay in this test only.
        old_policy = ('def driver_start(context, config):\n'
                      '    return config.get("friends", {}).get(context["friend"], {})\n')
        cases = (
            # An old policy.star and an old config.json, as a live server's profile still has them.
            (old_policy, {"friends": {"review": {"effort": "high"}}}, {"effort": "high"}),
            # The shipped policy.star over an old config.json: "friends" reads as "ais".
            (None, {"friends": {"review": {"effort": "high"}}}, {"effort": "high"}),
            # Both lists: "ais" wins.
            (None, {"ais": {"review": {"effort": "low"}}, "friends": {"review": {"effort": "high"}}}, {"effort": "low"}),
            # The new names alone, as Nexus writes them.
            (None, {"ais": {"review": {"effort": "max"}}}, {"effort": "max"}),
        )
        shipped = (self.profile / "policy.star").read_text()
        for source, config, expected in cases:
            with self.subTest(source=source, config=config):
                self.write(shipped if source is None else source)
                (self.profile / "config.json").write_text(json.dumps(config))
                run = self.check()
                self.assertEqual(run.returncode, 0, run.stderr)
                self.assertEqual(json.loads(run.stdout), expected)
                # An old name is said in the log, never read silently; the new names alone say nothing.
                said = [line for line in run.stderr.splitlines() if line.startswith("nexus_policy: old name")]
                self.assertEqual(len(said), (source is not None) + ("friends" in config), run.stderr)
        # Nexus writes only the new names: the shipped profile says "ai" and "ais", never the old ones.
        example = Path(__file__).parent / "example"
        self.assertNotIn("friend", (example / "policy.star").read_text().lower())
        self.assertEqual(set(json.loads((example / "config.json").read_text())), {"ais", "defaults"})

    def test_old_launcher_command_name_starts_the_driver_with_an_old_profile(self):
        # A live drivers file still says `nexus_policy friend-driver ... {friend}`, over a profile whose policy.star
        # reads context["friend"]: the launcher runs it as ai-driver, and the old policy gets its answer.
        root = self.profile.parent
        checkout = root / "home"
        checkout.mkdir()
        (checkout / "standing.md").write_text("standing instructions")
        for git in (["init"], ["add", "standing.md"],
                    ["-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-m", "home"]):
            subprocess.run(["git", "-C", str(checkout), *git], check=True, capture_output=True)
        registry = root / "registry"
        # A nova-config row: its kind is "friend", the one place the word stays.
        fixture = {"result": {"status": "ok"}, "items": [{"kind": "friend", "fields": {
            "name": "review", "harness": "codex", "enabled": True,
            "startup": {"home": str(checkout), "prefix": "open the home", "files": ["standing.md"]}}}]}
        registry.write_text("#!" + sys.executable + "\nprint(" + repr(json.dumps(fixture)) + ")\n")
        registry.chmod(0o700)
        (self.profile / "identities.json").write_text(json.dumps({"nova_config": [str(registry)]}))
        self.write('def driver_start(context, config):\n'
                   '    return config.get("friends", {}).get(context["friend"], {})\n')
        (self.profile / "config.json").write_text(json.dumps({"friends": {"review": {"effort": "high"}}}))
        capture = root / "driver.py"
        capture.write_text("import json,sys\nprint(json.dumps(sys.argv[1:-2]))\n")
        home = root / "ai-home"
        home.mkdir()
        for command in ("friend-driver", "ai-driver"):
            with self.subTest(command=command):
                run = subprocess.run([*self.command, command, str(self.profile), "review", "codex",
                                      sys.executable, str(capture), "--cwd", str(root)],
                                     env={**os.environ, "HOME": str(home)}, text=True, capture_output=True)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                self.assertEqual(json.loads(run.stdout.splitlines()[-1]), ["--cwd", str(root), "--effort", "high"])
                self.assertEqual("`nexus_policy friend-driver`; it is `ai-driver` now" in run.stderr,
                                 command == "friend-driver", run.stderr)
                self.assertIn('policy.star says "friend"', run.stderr)
                self.assertIn('under "friends"; it is "ais" now', run.stderr)

    def test_work_route_reaches_claude_and_antigravity_drivers_only(self):
        root = self.profile.parent
        checkout = root / "home"
        checkout.mkdir()
        (checkout / "standing.md").write_text("standing instructions")
        for git in (["init"], ["add", "standing.md"],
                    ["-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-m", "home"]):
            subprocess.run(["git", "-C", str(checkout), *git], check=True, capture_output=True)
        registry = root / "registry"
        capture = root / "driver.py"
        capture.write_text("import json,os\nprint(json.dumps(os.environ.get('NEXUS_WORK_ROUTES')))\n")
        route = {"repository": "org/project", "ghConfig": "/absolute/gh-review"}
        (self.profile / "work-routes.json").write_text(json.dumps({"review": route, "other": {"repository": "x/y"}}))
        (self.profile / "identities.json").write_text(json.dumps({"nova_config": [str(registry)]}))
        for harness, expected in (("claude", route), ("antigravity", route), ("codex", None)):
            with self.subTest(harness=harness):
                fixture = {"result": {"status": "ok"}, "items": [{"kind": "friend", "fields": {
                    "name": "review", "harness": harness, "enabled": True,
                    "startup": {"home": str(checkout), "prefix": "open the home", "files": ["standing.md"]}}}]}
                registry.write_text("#!" + sys.executable + "\nprint(" + repr(json.dumps(fixture)) + ")\n")
                registry.chmod(0o700)
                run = subprocess.run([*self.command, "ai-driver", str(self.profile), "review", harness,
                                      sys.executable, str(capture), "--cwd", str(root)],
                                     env={**os.environ, "HOME": str(root), "NEXUS_WORK_ROUTES": "inherited"}, text=True,
                                     capture_output=True)  # HOME in the test's own dir: ai-driver publishes ai-info under it, never the login's
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                got = json.loads(run.stdout.splitlines()[-1])
                self.assertEqual(json.loads(got) if got else got, expected)

    def test_deploy_logins_reach_only_their_own_ais_walled_driver(self):
        # ssh_logins (docs/policy.md "Deploy logins"): the launcher gives --ssh-login, tagged with the AI the server
        # named, with its own key, for the logins that list it only; the admin, unwalled, gets none; and the drivers
        # file can never give one.
        root = self.profile.parent
        checkout = root / "home"
        checkout.mkdir()
        (checkout / "standing.md").write_text("standing")
        for step in (["init"], ["add", "standing.md"],
                     ["-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-m", "home"]):
            subprocess.run(["git", "-C", str(checkout), *step], check=True, capture_output=True)
        registry = root / "registry"
        fields = {"name": "review", "harness": "codex", "enabled": True,
                  "startup": {"home": str(checkout), "prefix": "open the home", "files": ["standing.md"]}}

        def publish():
            fixture = {"result": {"status": "ok"}, "items": [{"kind": "friend", "fields": fields}]}
            registry.write_text("#!" + sys.executable + "\nprint(" + repr(json.dumps(fixture)) + ")\n")
            registry.chmod(0o700)
        (self.profile / "identities.json").write_text(json.dumps({"nova_config": [str(registry)]}))
        capture = root / "driver.py"
        capture.write_text("import json,sys,os\nargs=sys.argv[1:]\n"
                           "print(json.dumps([args,os.fdopen(int(args[-1])).read()]))\n")
        web = "web.tailbd3740.ts.net"
        profile_config = json.loads((self.profile / "config.json").read_text())
        (self.profile / "config.json").write_text(json.dumps({**profile_config, "ssh_logins": {
            "web": {"host": web, "host_key": web, "user": "web-deploy", "port": 22, "enabled": True,
                    "ais": ["review"]}}}))

        def launch(harness, *more):
            fields["harness"] = harness
            publish()
            run = subprocess.run([*self.command, "ai-driver", str(self.profile), "review", harness, sys.executable,
                                  str(capture), "--cwd", str(root), *more], capture_output=True, text=True)
            return run

        import nexus_policy
        home = nexus_policy.server_home()
        route = {"ai": "review", "host": web, "host_key": web, "key": os.path.join(home, ".ssh", "nexus-git-mas", "review"),
                 "known_hosts": os.path.join(home, ".ssh", "known_hosts"), "name": "web", "port": 22,
                 "user": "web-deploy"}
        for harness in ("codex", "grok", "muse", "antigravity", "claude"):
            with self.subTest(harness=harness):
                run = launch(harness)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                flags = json.loads(run.stdout)[0]
                given = [json.loads(flags[i + 1]) for i, flag in enumerate(flags) if flag == "--ssh-login"]
                self.assertEqual(given, [route])
                self.assertNotIn("nexus-git-mas/other", " ".join(flags))
        # The admin has no wall and takes no route.
        run = launch("claude", "--no-sandbox")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertNotIn("--ssh-login", json.loads(run.stdout)[0])
        # A --ssh-login on the drivers file's line is refused: only the launcher gives one.
        # A --ssh-login on the drivers file's line is refused in every spelling argparse would take: only the launcher
        # gives one.
        planted = json.dumps({**route, "ai": "other"})
        for spelled in (["--ssh-login", planted], ["--ssh-login=" + planted], ["--ssh-log", planted],
                        ["--ssh-l=" + planted]):
            with self.subTest(spelled=spelled[0][:12]):
                run = launch("codex", *spelled)
                self.assertEqual(run.returncode, 1)
                self.assertIn("--ssh-login is the launcher's own", run.stdout)
                # The driver never ran: what came out is the launcher's stand-in hello and its error.
                self.assertEqual([json.loads(line)["kind"] for line in run.stdout.splitlines()], ["hello", "error"])

    def test_no_driver_command_takes_an_ssh_login_in_any_spelling(self):
        # The launcher alone gives --ssh-login, to an ai-driver: on any driver command's own line (driver, ai-driver,
        # primary-driver) it is refused before anything runs, in every spelling the rpc driver's parser would take.
        capture = self.profile.parent / "never.py"
        capture.write_text("import sys\nprint('the driver ran')\n")
        commands = {
            "primary-driver": [*self.command, "primary-driver", "codex", sys.executable, str(capture)],
            "driver": [*self.command, "driver", str(self.profile), "review", sys.executable, str(capture)],
            "ai-driver": [*self.command, "ai-driver", str(self.profile), "review", "codex", sys.executable,
                          str(capture)],
        }
        route = '{"ai":"review"}'
        for name, command in commands.items():
            for spelled in (["--ssh-login", route], ["--ssh-login=" + route], ["--ssh-l", route], ["--ssh=" + route]):
                with self.subTest(command=name, spelled=spelled[0][:12]):
                    run = subprocess.run([*command, "--cwd", str(self.profile.parent), *spelled],
                                         capture_output=True, text=True)
                    self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
                    self.assertNotIn("the driver ran", run.stdout)
                    self.assertIn("--ssh-login is the launcher's own", run.stdout)
                    self.assertEqual([json.loads(line)["kind"] for line in run.stdout.splitlines()],
                                     ["hello", "error"])

    def test_every_ai_driver_gets_the_push_guard(self):
        # The launcher gives every AI's driver the push guard installed at ~/.nexus/server/push-guard, whatever its
        # harness, after the git settings its environment already carries (as with-push-guard did for Claude alone).
        root = self.profile.parent
        checkout = root / "home"
        checkout.mkdir()
        (checkout / "standing.md").write_text("standing instructions")
        for git in (["init"], ["add", "standing.md"],
                    ["-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-m", "home"]):
            subprocess.run(["git", "-C", str(checkout), *git], check=True, capture_output=True)
        registry = root / "registry"
        capture = root / "driver.py"
        capture.write_text("import json,os\nprint(json.dumps({k: v for k, v in os.environ.items() "
                           "if k.startswith('GIT_CONFIG')}))\n")
        # Every driver also gets no credential helper (no_keychain), after the inherited settings, before the guard.
        no_keychain = {"GIT_CONFIG_COUNT": "2", "GIT_CONFIG_KEY_1": "credential.helper", "GIT_CONFIG_VALUE_1": ""}
        (self.profile / "identities.json").write_text(json.dumps({"nova_config": [str(registry)]}))
        home = root / "login"
        installed = root / "installed-guard"
        (installed / "git-hooks").mkdir(parents=True)
        # Whatever the machine's umask (002 on some benches), the guard is the user's alone, as an install leaves it.
        for path in (installed, installed / "git-hooks"):
            path.chmod(0o755)
        inherited = {"GIT_CONFIG_COUNT": "1", "GIT_CONFIG_KEY_0": "core.fsmonitor", "GIT_CONFIG_VALUE_0": "false"}

        def launch(harness, extra=None):
            fixture = {"result": {"status": "ok"}, "items": [{"kind": "friend", "fields": {
                "name": "review", "harness": harness, "enabled": True,
                "startup": {"home": str(checkout), "prefix": "open the home", "files": ["standing.md"]}}}]}
            registry.write_text("#!" + sys.executable + "\nprint(" + repr(json.dumps(fixture)) + ")\n")
            registry.chmod(0o700)
            env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_CONFIG")}
            return subprocess.run([*self.command, "ai-driver", str(self.profile), "review", harness, sys.executable,
                                   str(capture), "--cwd", str(root)],
                                  env={**env, "HOME": str(home), **inherited, **(extra or {})}, text=True,
                                  capture_output=True)

        harnesses = ("claude", "codex", "grok", "muse", "antigravity")
        for harness in ("grok",):
            with self.subTest(harness=harness, guard="absent"):
                run = launch(harness)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                self.assertEqual(json.loads(run.stdout.splitlines()[-1]), {**inherited, **no_keychain})
                # The server says it once at its start (pushGuardNotice); the launcher runs per AI start and is silent.
                self.assertNotIn("push guard", run.stderr)
        (home / ".nexus/server").mkdir(parents=True, exist_ok=True)
        (home / ".nexus/server/push-guard").symlink_to(installed)
        for harness in harnesses:
            with self.subTest(harness=harness, guard="installed"):
                run = launch(harness)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                self.assertEqual(json.loads(run.stdout.splitlines()[-1]), {
                    **inherited, **no_keychain, "GIT_CONFIG_COUNT": "3", "GIT_CONFIG_KEY_2": "core.hooksPath",
                    "GIT_CONFIG_VALUE_2": str((installed / "git-hooks").resolve())})
                self.assertNotIn("push guard", run.stderr)
        with self.subTest("a count that is not a number"):
            from nexus_policy import push_guard
            with self.assertRaisesRegex(ValueError, "GIT_CONFIG_COUNT is not a number"):
                push_guard({"GIT_CONFIG_COUNT": "x"}, home)
        with self.subTest("a guard others can change"):
            (installed / "git-hooks").chmod(0o777)
            run = launch("muse")
            self.assertNotEqual(run.returncode, 0)
            self.assertIn("no one else can change", run.stdout)
        # primary-driver also gets the push guard and strips SSH_AUTH_SOCK / SSH_AGENT_PID across walled and admin sessions.
        (installed / "git-hooks").chmod(0o755)
        ssh_capture = root / "ssh_capture.py"
        ssh_capture.write_text("import json, os\nprint(json.dumps(dict(os.environ)))\n")
        for extra_args in ([], ["--no-sandbox"]):
            with self.subTest(primary=extra_args):
                run = subprocess.run(
                    [*self.command, "primary-driver", "claude", sys.executable, str(ssh_capture), "--cwd", str(root),
                     *extra_args],
                    env={**os.environ, "HOME": str(home), **inherited,
                         "SSH_AUTH_SOCK": "/tmp/agent.sock", "SSH_AGENT_PID": "9999"},
                    text=True, capture_output=True)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                got_env = json.loads(run.stdout.splitlines()[-1])
                self.assertNotIn("SSH_AUTH_SOCK", got_env)
                self.assertNotIn("SSH_AGENT_PID", got_env)
                self.assertEqual(got_env["GIT_CONFIG_COUNT"], "3")
                self.assertEqual((got_env["GIT_CONFIG_KEY_1"], got_env["GIT_CONFIG_VALUE_1"]), ("credential.helper", ""))
                self.assertEqual(got_env["GIT_CONFIG_KEY_2"], "core.hooksPath")
                self.assertEqual(got_env["GIT_CONFIG_VALUE_2"], str((installed / "git-hooks").resolve()))
                for name, value in (("GIT_TERMINAL_PROMPT", "0"), ("GIT_ASKPASS", "/usr/bin/false"),
                                    ("SSH_ASKPASS", "/usr/bin/false")):
                    self.assertEqual(got_env[name], value)

    def test_ai_identity_reaches_the_selected_driver(self):
        root = self.profile.parent
        checkout = root / "home"
        checkout.mkdir()
        def git(*args):
            subprocess.run(["git", "-C", str(checkout), *args], check=True, capture_output=True)
        git("init")
        (checkout / "standing.md").write_text("read my original instructions")
        git("add", "standing.md")
        git("-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-m", "home")
        # What another program changes in the working tree after the commit is not what the AI is told.
        (checkout / "standing.md").write_text("planted after the commit")
        registry = root / "registry"
        # A nova-config row: its kind is "friend", the one place the word stays.
        fixture = {"result": {"status": "ok"}, "items": [{"kind": "friend", "fields": {
            "name": "review", "harness": "codex", "model": "selected", "enabled": True}}]}
        startup = {"home": str(checkout), "prefix": "open the home", "files": ["standing.md"]}
        fixture["items"][0]["fields"]["startup"] = startup
        def publish():
            registry.write_text("#!" + sys.executable + "\nprint(" + repr(json.dumps(fixture)) + ")\n")
        publish()
        registry.chmod(0o700)
        config = {"nova_config": [str(registry)]}
        (self.profile / "identities.json").write_text(json.dumps(config))
        capture = root / "driver.py"
        capture.write_text("import json,sys,os\nargs=sys.argv[1:]\n"
                           "print(json.dumps([args,os.fdopen(int(args[-1])).read()]))\n")
        command = [*self.command, "ai-driver", str(self.profile), "review", "codex", sys.executable,
                   str(capture), "--cwd", str(root)]
        for args in ([], ["--resume", "existing"]):
            flags, prompt = json.loads(subprocess.check_output([*command, *args], text=True))
            self.assertIn("read my original instructions", prompt)
            self.assertNotIn("planted after the commit", prompt)
            self.assertIn("open the home", prompt)
            self.assertIn('"harness": "codex"', prompt)
            self.assertEqual(flags[flags.index("--model") + 1], "selected")
        self.assertNotIn("--write-dir", flags)
        # Configured directories are real ones, each its own real path (directory_refusal).
        shared = Path(os.path.realpath(root)) / "shared"
        for d in ("cache", "build", "docs", "own"):
            (shared / d).mkdir(parents=True)
        startup["writable_dirs"] = [str(shared / "cache"), str(shared / "build")]
        publish()
        flags, _ = json.loads(subprocess.check_output(command, text=True))
        self.assertEqual([flags[i+1] for i, flag in enumerate(flags) if flag == "--write-dir"], startup["writable_dirs"])
        # A Codex AI's git reaches GitHub through its driver on the person's login (git_grant.py), or on the AI's own
        # ssh alias once it has one.
        startup["repository"] = "https://github.com/example/review"
        publish()
        flags, _ = json.loads(subprocess.check_output(command, text=True))
        self.assertNotIn("--git-alias", flags)
        self.assertNotIn("--git-remote", flags)
        startup["github_ssh_alias"] = "github-review"
        publish()
        flags, _ = json.loads(subprocess.check_output(command, text=True))
        self.assertEqual(flags[flags.index("--git-alias") + 1], "github-review")
        # A second git host (docs/policy.md "Git hosts"). With none configured, a home there gets no grant and the
        # log says why; github.com's grant is what it was, flag for flag, whatever is configured.
        def launch(harness="codex", *more):
            each = list(command)
            each[each.index("codex")] = harness
            fixture["items"][0]["fields"]["harness"] = harness
            publish()
            run = subprocess.run([*each, *more], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            return json.loads(run.stdout)[0], run.stderr
        github = {"codex": launch("codex")[0], "claude": launch("claude")[0]}
        self.assertEqual(github["claude"][github["claude"].index("--git-remote") + 1],
                         "git@github-review:example/review.git")
        mas = "git-mas.tailbd3740.ts.net"
        listed = {mas: {"user": "git", "port": 22, "host_key": mas, "aliases": {"review": "git-mas-review",
                                                                                 "other": "git-mas-other"}}}
        profile_config = json.loads((self.profile / "config.json").read_text())
        def configure(hosts):
            (self.profile / "config.json").write_text(json.dumps(
                {**profile_config, **({"git_hosts": hosts} if hosts is not None else {})}))
        configure(listed)
        for harness in ("codex", "claude"):
            self.assertEqual(launch(harness)[0], github[harness], "github.com's grant is unchanged by the list")
        route = {"alias": "git-mas-review", "host": mas, "host_key": mas, "port": 22,
                 "repository": "mas-bandwidth/review", "user": "git"}
        for remote in (f"git@{mas}:mas-bandwidth/review.git", f"ssh://git@{mas}/mas-bandwidth/review",
                       f"{mas}:mas-bandwidth/review.git"):
            startup["repository"] = remote
            for harness in ("codex", "grok", "muse", "antigravity", "claude"):
                with self.subTest(remote=remote, harness=harness):
                    flags, said = launch(harness)
                    self.assertEqual(json.loads(flags[flags.index("--git-host") + 1]), route)
                    # The AI's own alias for that host, never the github one, and no github grant beside it.
                    self.assertNotIn("--git-alias", flags)
                    self.assertNotIn("--git-remote", flags)
                    self.assertNotIn("no git grant", said)
        # The admin has no wall and takes no grant.
        self.assertNotIn("--git-host", launch("claude", "--no-sandbox")[0])
        # No alias of its own for the host: no grant, never another AI's and never github's, and the log says so.
        listed[mas]["aliases"] = {"other": "git-mas-other"}
        configure(listed)
        for harness in ("codex", "claude"):
            flags, said = launch(harness)
            for flag in ("--git-host", "--git-alias", "--git-remote"):
                self.assertNotIn(flag, flags)
            self.assertNotIn("git-mas-other", " ".join(flags))
            self.assertIn("no git grant for review's home: review has no ssh alias of its own for " + mas, said)
        # A host that is not on the list, the list not configured at all, and a list that does not read: no grant.
        listed[mas]["aliases"] = {"review": "git-mas-review"}
        for hosts, remote, why in ((listed, "git@git.example.net:mas-bandwidth/review.git", "is not a git host this server reaches"),
                                   (None, f"git@{mas}:mas-bandwidth/review.git", "is not a git host this server reaches"),
                                   ({mas: {**listed[mas], "port": 0}}, f"git@{mas}:mas-bandwidth/review.git", ".port must be"),
                                   (listed, f"root@{mas}:mas-bandwidth/review.git", "is reached as git, not root")):
            configure(hosts)
            startup["repository"] = remote
            for harness in ("codex", "claude"):
                with self.subTest(remote=remote, harness=harness, why=why):
                    flags, said = launch(harness)
                    for flag in ("--git-host", "--git-alias", "--git-remote"):
                        self.assertNotIn(flag, flags)
                    self.assertIn("no git grant for review's home: ", said)
                    self.assertIn(why, said)
        # Extra routes (git_extra_routes): one more --git-host per host where the AI has its own alias and a list,
        # beside the home's route, which is unchanged; wherever the home is, github.com too.
        def hosts_of(flags):
            return [json.loads(flags[i + 1]) for i, flag in enumerate(flags) if flag == "--git-host"]
        extra_route = {"alias": "git-mas-review", "host": mas, "host_key": mas, "port": 22, "user": "git",
                       "repositories": ["mas-bandwidth/ideas", "robotgamedevelopers/*"]}
        listed[mas]["repos"] = {"review": ["mas-bandwidth/ideas", "robotgamedevelopers/*"], "other": ["x/*"]}
        configure(listed)
        startup["repository"] = f"git@{mas}:mas-bandwidth/review.git"
        for harness in ("codex", "grok", "muse", "antigravity", "claude"):
            with self.subTest(harness=harness, home="second host"):
                flags, said = launch(harness)
                self.assertEqual(hosts_of(flags), [route, extra_route])
                self.assertNotIn("no extra git route", said)
                self.assertNotIn("git-mas-other", " ".join(flags))
        startup["repository"] = "https://github.com/example/review"
        for harness in ("codex", "claude"):
            with self.subTest(harness=harness, home="github.com"):
                flags, _ = launch(harness)
                self.assertEqual(hosts_of(flags), [extra_route])
                # github.com's grant is what it was, flag for flag, with the extra route after it.
                self.assertEqual([f for f in flags if f != "--git-host" and f != json.dumps(
                    extra_route, sort_keys=True, separators=(",", ":"))], github[harness])
        self.assertNotIn("--git-host", launch("claude", "--no-sandbox")[0])
        # A list for the AI and no alias of its own there: no extra route, never another AI's alias, and the log says.
        listed[mas]["aliases"] = {"other": "git-mas-other"}
        configure(listed)
        flags, said = launch("codex")
        self.assertEqual(hosts_of(flags), [])
        self.assertNotIn("git-mas-other", " ".join(flags))
        self.assertIn("no extra git route for review: review has no ssh alias of its own for " + mas, said)
        # A repos that does not read refuses the whole list: no route at all, the home's on that host included.
        listed[mas]["aliases"] = {"review": "git-mas-review"}
        for bad in ({"review": ["*/*"]}, {"review": "robotgamedevelopers/*"}, {"review": ["o/../r"]}, []):
            listed[mas]["repos"] = bad
            configure(listed)
            for remote in (f"git@{mas}:mas-bandwidth/review.git", "https://github.com/example/review"):
                startup["repository"] = remote
                with self.subTest(repos=bad, remote=remote):
                    flags, said = launch("codex")
                    self.assertEqual(hosts_of(flags), [])
                    self.assertIn("no extra git route for review: config.json: git_hosts." + mas, said)
        del listed[mas]["repos"]
        configure(None)
        startup["repository"] = "https://github.com/example/review"
        self.assertEqual(launch("codex")[0], github["codex"])
        # Every harness takes readable_dirs and writable_dirs (the Nexus parity audit, 2026-11-30): read-only
        # directories were Claude's alone, and the launcher refused them for every other harness.
        startup["readable_dirs"] = [str(shared / "docs")]
        for harness in ("codex", "grok", "muse", "antigravity"):
            with self.subTest(harness=harness):
                fixture["items"][0]["fields"]["harness"] = harness
                publish()
                each = list(command)
                each[each.index("codex")] = harness
                run = subprocess.run(each, capture_output=True, text=True)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                flags, _ = json.loads(run.stdout)
                self.assertEqual([flags[i+1] for i, flag in enumerate(flags) if flag == "--read-dir"], [str(shared / "docs")])
                self.assertEqual([flags[i+1] for i, flag in enumerate(flags) if flag == "--write-dir"],
                                 startup["writable_dirs"])
        fixture["items"][0]["fields"]["harness"] = "codex"
        for key in ("repository", "github_ssh_alias", "readable_dirs"):
            startup.pop(key)
        startup["bus_listener"] = "127.0.0.1:6379"
        startup["bus_owner"] = "nexus-server"
        publish()
        flags, _ = json.loads(subprocess.check_output(command, text=True))
        self.assertNotIn("--bus-listener", flags)
        self.assertNotIn("127.0.0.1:6379", flags)
        self.assertIn("review@127.0.0.1:6379", flags)
        # Existing Claude listener grants remain driver-owned until explicitly transferred.
        startup.pop("bus_owner")
        fixture["items"][0]["fields"]["harness"] = "claude"
        publish()
        claude = list(command)
        claude[claude.index("codex")] = "claude"
        flags, _ = json.loads(subprocess.check_output(claude, text=True))
        self.assertEqual(flags[flags.index("--bus-listener") + 1], "review@127.0.0.1:6379")
        startup["bus_owner"] = "nexus-server"
        publish()
        flags, _ = json.loads(subprocess.check_output(claude, text=True))
        self.assertNotIn("--bus-listener", flags)
        self.assertEqual(flags[flags.index("--bus-sender") + 1], "review@127.0.0.1:6379")
        # The registry's old startup.no_sandbox grants nothing: the driver is limited as any other.
        startup["no_sandbox"] = True
        startup["writable_dirs"] = [str(shared / "own")]
        publish()
        flags, _ = json.loads(subprocess.check_output(claude, text=True))
        self.assertNotIn("--no-sandbox", flags)
        self.assertEqual(flags[flags.index("--limit") + 1], "cwd")
        # The server's --no-sandbox (ais.json's "admin") is the one mark: no limit and no grants are added.
        flags, _ = json.loads(subprocess.check_output([*claude, "--no-sandbox"], text=True))
        self.assertIn("--no-sandbox", flags)
        self.assertNotIn("--limit", flags)
        self.assertNotIn("--write-dir", flags)
        refused = subprocess.run([*claude, "--no-sandbox", "--limit", "cwd"], capture_output=True, text=True)
        self.assertNotEqual(refused.returncode, 0)
        startup.pop("no_sandbox")
        startup.pop("writable_dirs")
        startup.pop("bus_owner")
        startup.pop("bus_listener")
        fixture["items"][0]["fields"]["harness"] = "codex"
        publish()
        different = subprocess.run([*self.command, "identity", str(self.profile), "review", "--harness", "claude"],
                                   capture_output=True, text=True)
        self.assertNotEqual(different.returncode, 0)
        startup["files"] = ["../elsewhere"]
        publish()
        refused = subprocess.run(command, capture_output=True, text=True)
        self.assertNotEqual(refused.returncode, 0)
        self.assertEqual(json.loads(refused.stdout.splitlines()[1])["kind"], "error")

    def checked_ai(self, home):
        """A registry whose one AI, review on codex, has the given home; returns the launcher's command for it."""
        root = self.profile.parent
        registry = root / "registry"
        # A nova-config row: its kind is "friend", the one place the word stays.
        fixture = {"result": {"status": "ok"}, "items": [{"kind": "friend", "fields": {
            "name": "review", "harness": "codex", "enabled": True,
            "startup": {"home": str(home), "prefix": "open the home", "files": ["standing.md"]}}}]}
        registry.write_text("#!" + sys.executable + "\nprint(" + repr(json.dumps(fixture)) + ")\n")
        registry.chmod(0o700)
        (self.profile / "identities.json").write_text(json.dumps({"nova_config": [str(registry)]}))
        capture = root / "driver.py"
        capture.write_text("import json,sys\nprint(json.dumps(sys.argv[1:]))\n")
        return [*self.command, "ai-driver", str(self.profile), "review", "codex", sys.executable, str(capture),
                "--cwd", str(root), "--account", "work"]

    def committed_home(self):
        checkout = self.profile.parent / "home"
        checkout.mkdir()
        (checkout / "standing.md").write_text("standing instructions")
        for git in (["init"], ["add", "standing.md"],
                    ["-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-m", "home"]):
            subprocess.run(["git", "-C", str(checkout), *git], check=True, capture_output=True)
        return checkout

    def launched_context(self, harness, project, *extra):
        """The startup context the launcher hands a driver of `harness` whose --cwd is `project`."""
        root = self.profile.parent
        registry = root / "registry"
        fixture = {"result": {"status": "ok"}, "items": [{"kind": "friend", "fields": {
            "name": "review", "harness": harness, "enabled": True,
            "startup": {"home": str(self.home), "prefix": "open the home", "files": ["standing.md"]}}}]}
        registry.write_text("#!" + sys.executable + "\nprint(" + repr(json.dumps(fixture)) + ")\n")
        registry.chmod(0o700)
        (self.profile / "identities.json").write_text(json.dumps({"nova_config": [str(registry)]}))
        probe = root / "context.py"
        probe.write_text("import os, sys\nprint(os.fdopen(int(sys.argv[-1])).read(), end='')\n")
        server = root / "server-home"
        server.mkdir(exist_ok=True)
        return subprocess.check_output(
            [*self.command, "ai-driver", str(self.profile), "review", harness, sys.executable, str(probe),
             "--cwd", str(project), "--account", "work", *extra], env={**os.environ, "HOME": str(server)}, text=True)

    def test_the_projects_agents_md_reaches_every_harness_once(self):
        import nexus_policy
        self.home = self.committed_home()
        project = self.profile.parent / "project"
        project.mkdir()
        (project / "AGENTS.md").write_text("# Rules\nNever say friend.\n")
        # Every harness of the shared corpus (tests/driver/agents_md_cases.json), and admin or not: a harness added to
        # the corpus is launched here, and one the launcher cannot take fails.
        corpus = json.loads((Path(__file__).resolve().parents[1] / "tests" / "driver" / "agents_md_cases.json").read_text())
        harnesses = [case["harness"] for case in corpus["cases"]]
        self.assertEqual(harnesses[0], "claude")
        self.assertEqual(corpus["block"]["begin"], nexus_policy.PROJECT_AGENTS_BEGIN)
        self.assertEqual(corpus["block"]["end"], nexus_policy.PROJECT_AGENTS_END)
        for harness, admin in [(h, a) for h in harnesses for a in (False, True)]:
            with self.subTest(harness=harness, admin=admin):
                context = self.launched_context(harness, project, *(["--no-sandbox"] if admin else []))
                self.assertIn("standing instructions", context)
                self.assertEqual(context.count(nexus_policy.PROJECT_AGENTS_BEGIN), 1)
                body = context.split(nexus_policy.PROJECT_AGENTS_BEGIN + "\n", 1)[1]
                self.assertTrue(body.startswith(f"The project's rules, from {project}/AGENTS.md:\n\n# Rules\n"
                                                "Never say friend.\n"))
                self.assertIn(nexus_policy.PROJECT_AGENTS_END, body)
                # The nexus tools' table still follows, after the block.
                self.assertIn("use the nexus MCP tools", body.split(nexus_policy.PROJECT_AGENTS_END, 1)[1])
        # --project-root names the project when it is given (Antigravity's room is its --cwd).
        room = self.profile.parent / "room"
        room.mkdir()
        context = self.launched_context("antigravity", room, "--project-root", str(project))
        self.assertIn("Never say friend", context)

    def test_an_agents_md_that_cannot_be_given_is_named_never_read_through(self):
        import nexus_policy
        self.home = self.committed_home()
        project = self.profile.parent / "project"
        project.mkdir()
        # Absent: nothing is added.
        self.assertNotIn(nexus_policy.PROJECT_AGENTS_BEGIN, self.launched_context("grok", project))
        secret = self.profile.parent / "secret"
        secret.write_text("TOKEN-VALUE\n")
        cases = {
            "a link": lambda: (project / "AGENTS.md").symlink_to(secret),
            "a hard link": lambda: os.link(secret, project / "AGENTS.md"),
            "a folder": lambda: (project / "AGENTS.md").mkdir(),
        }
        for name, make in cases.items():
            with self.subTest(name=name):
                make()
                try:
                    context = self.launched_context("muse", project)
                finally:
                    target = project / "AGENTS.md"
                    target.rmdir() if target.is_dir() and not target.is_symlink() else target.unlink()
                self.assertNotIn("TOKEN-VALUE", context)
                self.assertIn(f"{project}/AGENTS.md was not read", context)
                self.assertEqual(context.count(nexus_policy.PROJECT_AGENTS_BEGIN), 1)
        # Past the cap: named, with where it is, never cut.
        (project / "AGENTS.md").write_text("x" * (nexus_policy.MAX_PROJECT_AGENTS + 1))
        context = self.launched_context("claude", project)
        self.assertIn(f"{project}/AGENTS.md is too large to give here whole", context)
        self.assertNotIn("xxxx", context)
        # Under the cap but past the room the standing instructions leave: named too, and the context still fits.
        self.assertEqual(nexus_policy.project_agents(str(project), 1000).count("too large"), 1)
        (project / "AGENTS.md").write_text("y" * 2000)
        self.assertIn("too large", nexus_policy.project_agents(str(project), 1000))
        self.assertIn("y" * 2000, nexus_policy.project_agents(str(project), 100000))

    def test_the_opening_names_one_path_for_a_linked_home(self):
        # Rowan, 2026-12-01: "Two paths for one self": the opening named the configured path, the AI's own files the
        # link's; the opening names the real path, and the configured one only as another name for it.
        import ai_identity
        home = self.committed_home()
        link = self.profile.parent / "linked-home"
        link.symlink_to(home)
        self.checked_ai(link)
        config = json.loads((self.profile / "identities.json").read_text())
        prompt, identity = ai_identity.resolve(config, "review", "codex")
        real = str(home.resolve())
        self.assertIn(f"Home checkout: {real} (the same folder as {link}, a link to it)", prompt)
        self.checked_ai(home.resolve())
        config = json.loads((self.profile / "identities.json").read_text())
        prompt, _ = ai_identity.resolve(config, "review", "codex")
        self.assertIn(f"Home checkout: {real}\n", prompt)

    def test_check_starts_the_driver_and_publishes_nothing(self):
        server = self.profile.parent / "server-home"
        server.mkdir()
        command = self.checked_ai(self.committed_home())
        env = {**os.environ, "HOME": str(server)}
        run = subprocess.run([*command, "--check"], env=env, text=True, capture_output=True)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        flags = json.loads(run.stdout)
        self.assertEqual(flags[flags.index("--cwd"):flags.index("--check") + 1],
                         ["--cwd", str(self.profile.parent), "--account", "work", "--check"])
        self.assertEqual(flags[-2], "--startup-context-fd")
        self.assertEqual(list(server.iterdir()), [], "a check writes no ai-info")
        # A start publishes the AI's information as before.
        subprocess.run(command, env=env, check=True, capture_output=True)
        self.assertTrue((server / ".nexus/server/ai-info/review.json").is_file())

    def test_check_names_an_unreadable_home(self):
        missing = self.profile.parent / "no-such-home"
        command = self.checked_ai(missing)
        for extra, features in ((["--check"], ["limit", "check"]), ([], ["limit"])):
            with self.subTest(extra=extra):
                run = subprocess.run([*command, *extra], text=True, capture_output=True)
                self.assertEqual(run.returncode, 1)
                hello, error = map(json.loads, run.stdout.splitlines())
                self.assertEqual((hello["kind"], hello["features"]), ("hello", features))
                self.assertEqual(error["kind"], "error")
                self.assertIn(str(missing), error["cause"])
                if extra:
                    self.assertEqual((error["check"], error["path"], error["errno"]), ("home", str(missing), "ENOENT"))
                else:
                    self.assertNotIn("check", error)

    def test_check_names_a_bad_definition(self):
        command = self.checked_ai(self.committed_home())
        (self.profile / "identities.json").write_text(json.dumps({"nova_config": "not a command"}))
        run = subprocess.run([*command, "--check"], text=True, capture_output=True)
        self.assertEqual(run.returncode, 1)
        hello, error = map(json.loads, run.stdout.splitlines())
        self.assertEqual((hello["features"], error["check"]), (["limit", "check"], "definition"))

    def test_a_home_the_server_cannot_list(self):
        import errno
        from unittest import mock
        import ai_identity
        home = self.committed_home()
        command = self.checked_ai(home)
        config = json.loads((self.profile / "identities.json").read_text())
        expected = errno.EACCES
        listdir = refused = os.listdir
        if os.geteuid() == 0:
            # chmod does not stop root: os.listdir refuses the home as macOS privacy does.
            expected = errno.EPERM
            def refused(path="."):
                if os.fspath(path) == str(home):
                    raise PermissionError(errno.EPERM, os.strerror(errno.EPERM), str(home))
                return listdir(path)
        home.chmod(0)
        self.addCleanup(home.chmod, 0o700)
        with mock.patch.object(ai_identity.os, "listdir", refused):
            with self.assertRaises(ai_identity.HomeUnreadable) as caught:
                ai_identity.resolve(config, "review", "codex")
        self.assertEqual((caught.exception.path, caught.exception.errno), (str(home), expected))
        self.assertIn(str(home), str(caught.exception))
        self.assertIn(os.strerror(expected), str(caught.exception))
        if os.geteuid() != 0:
            run = subprocess.run([*command, "--check"], text=True, capture_output=True)
            error = json.loads(run.stdout.splitlines()[1])
            self.assertEqual((error["check"], error["path"], error["errno"]), ("home", str(home), "EACCES"))

    def test_bus_roster_and_subscription_grants(self):
        root = self.profile.parent
        registry = root / "registry"
        # nova-config's command is "friend list"; the word stays at this boundary.
        registry.write_text("#!" + sys.executable + "\nimport pathlib,sys\n"
                            "assert sys.argv[1:] == ['friend','list','--json']\n"
                            "with pathlib.Path(__file__).with_name('reads').open('a') as counter: counter.write('1')\n"
                            "print(pathlib.Path(__file__).with_name('rows.json').read_text())\n")
        registry.chmod(0o700)
        (self.profile / "identities.json").write_text(json.dumps({"nova_config": [str(registry)]}))

        def row(name, harness, startup, enabled=True):
            # A nova-config row: its kind is "friend", the one place the word stays.
            return {"kind": "friend", "fields": {"name": name, "harness": harness,
                    "enabled": enabled, "startup": startup}}

        def query(command, rows):
            (root / "rows.json").write_text(json.dumps({"result": {"status": "ok"}, "items": rows}))
            reads = root / "reads"
            reads.write_text("")
            result = subprocess.run([*self.command, command, str(self.profile)], capture_output=True, text=True)
            self.assertEqual(reads.read_text(), "1")
            return result

        grant = {"bus_owner": "nexus-server", "bus_listener": "127.0.0.1:6379"}
        without_startup = row("five", "new-harness", None)
        del without_startup["fields"]["startup"]
        remote_name = "external-" + "x" * 119
        remote_harness = "custom:Runtime/v2.1"
        remote = row(remote_name, remote_harness, {"bus_owner": "remote-node", "bus_listener": "remote.example:6380"})
        rows = [row("one", "codex", grant), row("two", "claude", {"bus_listener": "127.0.0.1:6379"}),
                row("three", "claude", grant, False), row("four", "muse", {}), without_startup,
                row("six", "other", grant), remote, row("seven", "other", {"bus_listener": "remote.example:6380"}),
                {"kind": "machine", "fields": {"name": "elsewhere"}}]
        marker = "nexus-bus-roster-v1\n"
        expected = {"bus-grants": "one\tcodex\t127.0.0.1:6379\nsix\tother\t127.0.0.1:6379\n",
                    "bus-roster": marker + "one\tcodex\t127.0.0.1:6379\ntwo\tclaude\t\nfour\tmuse\t\n"
                                           "five\tnew-harness\t\nsix\tother\t127.0.0.1:6379\n"
                                           f"{remote_name}\t{remote_harness}\t\nseven\tother\t\n"}
        invalid_rows = [row("bad", "claude", dict(grant, bus_listener=address))
                        for address in ("::1:6379", "127.0.0.1:65536", "127.0.0.1:0", "db:6379", "", None)]
        invalid_rows += [row("two", "other", {}), row("bad\tname", "codex", {}), row("bad", "bad route", {}),
                         row("bad", "codex", []), row(remote_name + "x", remote_harness, {}),
                         row("bad", "codex", {}, enabled="true")]
        for command, output in expected.items():
            with self.subTest(command=command):
                got = query(command, rows)
                self.assertEqual(got.returncode, 0, got.stderr)
                self.assertEqual(got.stdout, output)
                empty = query(command, [])
                self.assertEqual(empty.returncode, 0, empty.stderr)
                self.assertEqual(empty.stdout, marker if command == "bus-roster" else "")
                for invalid in invalid_rows:
                    with self.subTest(row=invalid):
                        refused = query(command, [*rows, invalid])
                        self.assertNotEqual(refused.returncode, 0)
                        self.assertEqual(refused.stdout, "")

    def test_refusals(self):
        sources = ['load("other.star", "x")', 'print("unframed output")',
                   'def driver_start(x, y): return {"command": "other"}',
                   'def driver_start(x, y): return {"model": "--account"}',
                   'def driver_start(x, y): return {"effort": "unbounded"}',
                   'def driver_start(x, y): return {"effort": str([i for i in range(1000000)][-1])}']
        for source in sources:
            with self.subTest(source=source):
                self.write(source)
                result = self.check()
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, "")
                self.assertTrue(result.stderr)

    def test_bad_policy_never_runs_driver(self):
        self.write('def driver_start(x, y): return {"limit": False}')
        program = self.profile.parent / "would_run.py"
        program.write_text("raise SystemExit(42)")
        result = subprocess.run([*self.command, "driver", str(self.profile), "review",
                                 sys.executable, str(program)], capture_output=True, text=True)
        self.assertEqual(result.returncode, 1)
        hello, error = map(json.loads, result.stdout.splitlines())
        self.assertEqual(hello["kind"], "hello")
        self.assertIn("only model and effort", error["cause"])

    def test_unreadable_home_is_said_in_words_after_a_limit_hello(self):
        # A home the server's user cannot read (on macOS, a drive privacy keeps from nexus-server's children): the
        # launcher's stand-in hello names "limit", so a limited AI is not refused for the limit, and the error after
        # it says what happened and what to do, never to turn the limit off.
        root = self.profile.parent
        home = root / "locked-home"
        home.mkdir()
        registry = root / "registry"
        fixture = {"result": {"status": "ok"}, "items": [{"kind": "friend", "fields": {
            "name": "cy", "harness": "grok", "enabled": True,
            "startup": {"home": str(home), "prefix": "open the home", "files": ["standing.md"]}}}]}
        (self.profile / "identities.json").write_text(json.dumps({"nova_config": [str(registry)]}))
        program = root / "would_run.py"
        program.write_text("raise SystemExit(42)")
        home.chmod(0)
        self.addCleanup(home.chmod, 0o700)
        for harness in ("grok", "codex", "claude"):
            with self.subTest(harness=harness):
                fixture["items"][0]["fields"]["harness"] = harness
                registry.write_text("#!" + sys.executable + "\nprint(" + repr(json.dumps(fixture)) + ")\n")
                registry.chmod(0o700)
                result = subprocess.run([*self.command, "ai-driver", str(self.profile), "cy", harness,
                                         sys.executable, str(program), "--limit", "cwd"],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 1)
                hello, error = map(json.loads, result.stdout.splitlines())
                self.assertEqual(hello["kind"], "hello")
                self.assertIn("limit", hello["features"])
                self.assertEqual(error["kind"], "error")
                self.assertIn(f"cy's home folder ({home}) can't be read", error["cause"])
                self.assertNotIn("git could not read", error["cause"])
                self.assertNotIn("limit", error["cause"] + error["fix"])

    def test_the_evaluation_deadline_is_an_argument_and_stops_the_evaluator(self):
        # Time is an argument: a clock that is past the deadline at its second reading stops the evaluator at once,
        # whatever the machine's load, and says so. The limits themselves are not the test's to change.
        from nexus_policy import EVALUATION_CPU_SECONDS, EVALUATION_SECONDS, decision
        self.assertEqual((EVALUATION_SECONDS, EVALUATION_CPU_SECONDS), (3, 2))
        context = {"ai": "review", "provider": "claude", "account": "", "resuming": False}
        readings = iter([100.0, 100.0 + EVALUATION_SECONDS])
        with self.assertRaisesRegex(ValueError, "driver_start did not finish within 3 seconds"):
            decision(self.profile.absolute(), context, clock=lambda: next(readings))
        with self.assertRaises(ChildProcessError):
            os.waitpid(-1, os.WNOHANG)  # the stopped evaluator was reaped
        self.assertEqual(decision(self.profile.absolute(), context, clock=lambda: 0.0), {})

    def test_an_evaluator_killed_by_a_signal_is_named(self):
        # A signal in place of an answer (SIGKILL is the CPU limit's) is an error with its cause, never an empty answer.
        import nexus_policy
        def killed(profile, context):
            os.kill(os.getpid(), 9)
        real = nexus_policy.evaluate
        nexus_policy.evaluate = killed
        self.addCleanup(setattr, nexus_policy, "evaluate", real)
        context = {"ai": "review", "provider": "claude", "account": "", "resuming": False}
        with self.assertRaisesRegex(ValueError, "policy evaluator exited -9 [(]stopped at its 2 s CPU limit"):
            nexus_policy.decision(self.profile.absolute(), context, clock=lambda: 0.0)

    def test_profile_file_links_refused(self):
        config = self.profile / "config.json"
        saved = self.profile.parent / "elsewhere"
        config.rename(saved)
        config.symlink_to(saved)
        self.assertNotEqual(self.check().returncode, 0)



class PrivateFolders(unittest.TestCase):
    def test_ai_info_folders_are_owner_only_under_umask_002(self):
        # hetzner2's login umask: Path.mkdir(parents=True) left ~/.nexus and ~/.nexus/server 0775, and the RPC driver
        # then refused every account below them ("Unsafe ownership or permissions on the named account path").
        import nexus_policy
        old = os.umask(0o002)
        try:
            with tempfile.TemporaryDirectory() as root:
                target = Path(root) / ".nexus/server/ai-info"
                nexus_policy.private_dirs(target)
                nexus_policy.private_dirs(target)   # again: nothing to make, nothing refused
                for folder in (".nexus", ".nexus/server", ".nexus/server/ai-info"):
                    self.assertEqual((Path(root) / folder).stat().st_mode & 0o777, 0o700, folder)
        finally:
            os.umask(old)


class GitHosts(unittest.TestCase):
    """The launcher's reading of the closed list of git hosts and of a home's remote (nexus_policy git_hosts,
    git_remote, git_route), on the cases the server rules answer too (tests/policy/git_host_cases.json,
    tests/server/git_hosts_test.cpp). Pure: no files but the cases, no processes, no network."""

    def setUp(self):
        import nexus_policy
        self.policy = nexus_policy
        self.cases = json.loads((Path(__file__).parent.parent / "tests/policy/git_host_cases.json").read_text())
        self.config = {"git_hosts": json.loads(self.cases["git_hosts"])}

    def test_every_remote_is_read_or_refused_as_the_cases_say(self):
        answered = refused = 0
        for case in self.cases["remotes"]:
            with self.subTest(remote=case["remote"]):
                where, why = self.policy.git_remote(self.config, case["remote"])
                if "refused" in case:
                    refused += 1
                    self.assertIsNone(where)
                    self.assertIn(case["refused"], why)
                else:
                    answered += 1
                    self.assertIsNone(why)
                    self.assertEqual((where["host"], where["repository"]), (case["host"], case["repository"]))
                    # With no list configured only github.com answers.
                    bare, _ = self.policy.git_remote({}, case["remote"])
                    self.assertEqual(bare is not None, case["host"] == "github.com")
        self.assertGreaterEqual(answered, 8)
        self.assertGreaterEqual(refused, 8)

    def test_a_list_that_does_not_read_answers_no_configured_host(self):
        mas = "git@git-mas.tailbd3740.ts.net:mas-bandwidth/rowan.git"
        for text in self.cases["bad_git_hosts"]:
            with self.subTest(git_hosts=text):
                config = {"git_hosts": json.loads(text)}
                hosts, why = self.policy.git_hosts(config)
                self.assertIsNone(hosts)
                self.assertIn("config.json: git_hosts", why)
                self.assertEqual(self.policy.git_route(config, "rowan", mas), (None, why))
                # And no extra route either: a list that does not read gives none, never a broader one.
                self.assertEqual(self.policy.git_extra_routes(config, "rowan"), ([], [why]))
                # github.com still answers as built in, and is never this route's to give.
                where, _ = self.policy.git_remote(config, "https://github.com/o/r")
                self.assertEqual(where["target"], {"host": "github.com", "address": "github.com", "user": "git",
                                                   "port": 22, "host_key": "github.com"})

    def test_a_route_is_the_ais_own_alias_for_its_homes_host(self):
        mas = "git-mas.tailbd3740.ts.net"
        route, why = self.policy.git_route(self.config, "rowan", f"git@{mas}:mas-bandwidth/rowan.git")
        self.assertIsNone(why)
        self.assertEqual(route, {"host": mas, "user": "git", "port": 22, "host_key": mas, "alias": "git-mas-rowan",
                                 "repository": "mas-bandwidth/rowan"})
        self.assertEqual(self.policy.git_route(self.config, "emma", f"ssh://git@{mas}/mas-bandwidth/emma")[0]["alias"],
                         "git-mas-emma")
        # No alias of its own: refused, naming what to add; never rowan's or emma's, never a default.
        route, why = self.policy.git_route(self.config, "aurora", f"git@{mas}:mas-bandwidth/aurora.git")
        self.assertIsNone(route)
        self.assertIn("aurora has no ssh alias of its own for " + mas, why)
        # A host with no aliases at all gives no one a route.
        self.assertIsNone(self.policy.git_route(self.config, "rowan", "forge@git.alt.example:team/tool.kit.git")[0])
        # github.com, no remote and a remote this does not read are not this route's: (None, None), as before.
        for remote in ("https://github.com/o/r", "git@github.com:o/r.git", "", "not a remote", "file:///o/r.git"):
            self.assertEqual(self.policy.git_route(self.config, "rowan", remote), (None, None))
        # An unknown host is refused, never routed.
        route, why = self.policy.git_route(self.config, "rowan", "git@git.example.net:mas-bandwidth/rowan.git")
        self.assertIsNone(route)
        self.assertIn("is not a git host this server reaches", why)

    def test_extra_routes_are_the_cases_and_each_the_ais_own_alias(self):
        for case in self.cases["extra_routes"]:
            with self.subTest(ai=case["ai"]):
                routes, refusals = self.policy.git_extra_routes(self.config, case["ai"])
                self.assertEqual(routes, case["routes"])
                self.assertEqual(len(refusals), len(case["refused"]))
                for said, expected in zip(refusals, case["refused"]):
                    self.assertIn(expected, said)
                # An AI's routes carry its own alias and no other AI's, whatever the list holds.
                for route in routes:
                    self.assertEqual(route["alias"], self.config["git_hosts"][route["host"]]["aliases"][case["ai"]])
        # The home route is git_route's alone, unchanged by repos: the same object as before there were extra routes.
        mas = "git-mas.tailbd3740.ts.net"
        self.assertEqual(self.policy.git_route(self.config, "rowan", f"git@{mas}:mas-bandwidth/rowan.git")[0],
                         {"host": mas, "user": "git", "port": 22, "host_key": mas, "alias": "git-mas-rowan",
                          "repository": "mas-bandwidth/rowan"})
        # No list at all: no routes, nothing said.
        self.assertEqual(self.policy.git_extra_routes({}, "rowan"), ([], []))

    def test_repo_patterns_match_exactly_and_owner_star_only_within_the_owner(self):
        matches = self.policy.git_repo_matches
        self.assertTrue(matches("robotgamedevelopers/*", "robotgamedevelopers/nexus"))
        self.assertTrue(matches("mas-bandwidth/ideas", "mas-bandwidth/ideas"))
        for pattern, repository in (("robotgamedevelopers/*", "robotgamedevelopers-evil/nexus"),
                                    ("robotgamedevelopers/*", "Robotgamedevelopers/nexus"),
                                    ("robotgamedevelopers/*", "robotgamedeveloper/nexus"),
                                    ("robotgamedevelopers/*", "other/robotgamedevelopers"),
                                    ("robotgamedevelopers/*", "robotgamedevelopers/a/b"),
                                    ("mas-bandwidth/ideas", "mas-bandwidth/Ideas"),
                                    ("mas-bandwidth/ideas", "mas-bandwidth/ideas-x"),
                                    ("mas-bandwidth/ideas", "mas-bandwidth/idea")):
            self.assertFalse(matches(pattern, repository), (pattern, repository))
        for good in ("o/r", "o/*", "Owner_1/r.e-p_o", "o/r.gitx"):
            self.assertTrue(self.policy.is_git_repo_pattern(good), good)
        for bad in ("*/*", "*", "o/*x", "o/x*", "o", "o/", "/r", "o/r.git", "o/..", "o/.", "o/a..b", "../r", "o/%2e",
                    "o%2fr", "o/a/b", "o/r ", "-o/r", "o/\u0131", "", None, 7, ["o/r"], "o/" + "r" * 600):
            self.assertFalse(self.policy.is_git_repo_pattern(bad), bad)


class SshLogins(unittest.TestCase):
    """The launcher's reading of the deploy logins (nexus_policy ssh_logins, ssh_login_flags; docs/policy.md "Deploy
    logins"): each AI gets only the logins that list it, tagged with its name, its key and known_hosts derived from its
    name and the server login's home alone. Pure: no files, no processes."""

    WEB = "web.tailbd3740.ts.net"
    VG = "virtualgo.tailbd3740.ts.net"
    HOME = "/srv/home"

    def setUp(self):
        import nexus_policy
        self.policy = nexus_policy
        self.config = {"ssh_logins": {
            "web": {"host": self.WEB, "host_key": self.WEB, "user": "web-deploy", "port": 22, "enabled": True,
                    "ais": ["stella", "emma"]},
            "virtualgo": {"host": self.VG, "host_key": self.VG, "user": "vg-deploy", "port": 22, "enabled": False,
                          "ais": ["stella"]}}}

    def flags(self, config, ai, login="person"):
        values, said = self.policy.ssh_login_flags(config, ai, login, self.HOME)
        return [json.loads(v) for v in values], said

    def test_each_ai_gets_its_own_key_and_only_enabled_logins(self):
        routes, said = self.flags(self.config, "stella")
        self.assertEqual(said, [])
        self.assertEqual(routes, [{"ai": "stella", "host": self.WEB, "host_key": self.WEB,
                                   "key": "/srv/home/.ssh/nexus-git-mas/stella",
                                   "known_hosts": "/srv/home/.ssh/known_hosts", "name": "web", "port": 22,
                                   "user": "web-deploy"}])
        # Emma gets hers, never Stella's key; an AI the list does not name gets none.
        routes, _ = self.flags(self.config, "emma")
        self.assertEqual([(r["ai"], r["key"]) for r in routes], [("emma", "/srv/home/.ssh/nexus-git-mas/emma")])
        self.assertEqual(self.flags(self.config, "aurora"), ([], []))
        # A disabled entry gives no one a route; enabling it gives Stella both, in the order of the names.
        self.config["ssh_logins"]["virtualgo"]["enabled"] = True
        routes, _ = self.flags(self.config, "stella")
        self.assertEqual([(r["name"], r["user"]) for r in routes], [("virtualgo", "vg-deploy"), ("web", "web-deploy")])
        del self.config["ssh_logins"]["virtualgo"]["enabled"]
        self.assertEqual(len(self.flags(self.config, "stella")[0]), 1, "enabled is off unless the list says true")
        self.assertEqual(self.flags({}, "stella"), ([], []))
        values, _ = self.policy.ssh_login_flags(self.config, "stella", "person", self.HOME)
        self.assertEqual(values, [json.dumps(json.loads(values[0]), sort_keys=True, separators=(",", ":"))])
        # The key is never configuration's: a key, alias or known_hosts field is unknown.
        for field in ("key", "aliases", "known_hosts", "identity_file"):
            listed = {"web": {**self.config["ssh_logins"]["web"], field: "x"}}
            self.assertIsNone(self.policy.ssh_logins({"ssh_logins": listed}, "person")[0], field)

    def test_a_list_that_does_not_read_gives_no_one_any_login(self):
        def entry(**change):
            base = dict(self.config["ssh_logins"]["web"])
            base.update(change)
            return {k: v for k, v in base.items() if v is not None}
        bad = {
            "root": ({"web": entry(user="root")}, "never a deploy login"),
            "nova": ({"web": entry(user="nova")}, "never a deploy login"),
            "the server's login": ({"web": entry(user="person")}, "never a deploy login"),
            "a user that is no login": ({"web": entry(user="Web Deploy")}, ".user must be"),
            "an unknown field": ({"web": entry(command="sh")}, "unknown field 'command'"),
            "a host that is no name": ({"web": entry(host="-oProxyCommand=x")}, ".host must be"),
            "no host key name": ({"web": entry(host_key=None)}, ".host_key must be"),
            "a port out of range": ({"web": entry(port=0)}, ".port must be"),
            "a port as text": ({"web": entry(port="22")}, ".port must be"),
            "enabled as text": ({"web": entry(enabled="yes")}, ".enabled must be"),
            "ais not a list": ({"web": entry(ais={"stella": "x"})}, ".ais must be"),
            "an AI twice": ({"web": entry(ais=["stella", "stella"])}, ".ais must be"),
            "an AI that is a path": ({"web": entry(ais=["../rowan"])}, ".ais must be"),
            "an AI with ..": ({"web": entry(ais=["a..b"])}, ".ais must be"),
            "a name that is no name": ({"Web": entry()}, "is not a name"),
            "a list that is no object": (["web"], "must be an object"),
        }
        for what, (listed, why) in bad.items():
            with self.subTest(what):
                logins, refusal = self.policy.ssh_logins({"ssh_logins": listed}, "person")
                self.assertIsNone(logins)
                self.assertIn(why, refusal)
                for ai in ("stella", "emma"):
                    routes, said = self.flags({"ssh_logins": listed}, ai)
                    self.assertEqual(routes, [])
                    self.assertEqual(said, [f"no deploy login for {ai}: {refusal}"])
                    self.assertIn("config.json: ssh_logins", said[0])

    def test_the_server_login_and_home_are_read_from_the_process(self):
        import pwd
        entry = pwd.getpwuid(os.getuid())
        self.assertEqual(self.policy.server_login(), entry.pw_name)
        self.assertEqual(self.policy.server_home(), os.path.realpath(entry.pw_dir))
        logins, why = self.policy.ssh_logins({"ssh_logins": {"web": {
            **self.config["ssh_logins"]["web"], "user": self.policy.server_login()}}}, self.policy.server_login())
        self.assertIsNone(logins)
        self.assertIn("never a deploy login", why)

    def test_the_drivers_file_names_no_ssh_login_in_any_spelling(self):
        names = self.policy.names_ssh_login
        for arguments in (["--ssh-login", "{}"], ["--ssh-login={}"], ["--ssh-log", "{}"], ["--ssh-l={}"], ["--ssh"],
                          ["--cwd", "/w", "--ss={}"], ["--s", "x"]):
            self.assertTrue(names(arguments), arguments)
        for arguments in (["--cwd", "/w", "--model", "m"], ["--setting-sources", "user"], ["--", "x"], ["-s"],
                          ["--sshlogin"], ["--ssh-logins"]):
            self.assertFalse(names(arguments), arguments)


if __name__ == "__main__":
    unittest.main()
