"""Per-AI post-quantum fleet ssh: the key path is named, never opened."""
import asyncio
import shlex
import shutil
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import broker_tools

JOB = "0123456789abcdef"
AMD = "amd-1.tailbd3740.ts.net"


def machines():
    return [
        ("amd-1", AMD, "linux"),
        ("mini-m5", "mini-m5.tailbd3740.ts.net", "darwin"),
        ("macbook", "macbook.tailbd3740.ts.net", "darwin"),
        ("hetzner-1", "hetzner-1.tailbd3740.ts.net", "linux"),
        ("crash", "crash.tailbd3740.ts.net", "linux"),
        ("uptime", "uptime.tailbd3740.ts.net", "linux"),
        ("git-mas", "git-mas.tailbd3740.ts.net", "linux"),
        ("git-robot", "git-robot.tailbd3740.ts.net", "linux"),
        ("web", "web.tailbd3740.ts.net", "linux"),
        ("mail", "mail.tailbd3740.ts.net", "linux"),
        ("captain", "captain.tailbd3740.ts.net", "linux"),
        ("captain-ci", "captain.tailbd3740.ts.net", "linux"),
        ("h", "", "linux"),
    ]


def ssh(arguments, work, keys, **kw):
    rows = machines()
    if arguments.get("action") == "run":
        arguments = {"job": JOB, **arguments}
    return broker_tools.ssh_argv(
        arguments, str(work), str(work),
        machines=[(name, address) for name, address, _os in rows],
        local=lambda host: False, ai=kw.get("ai", "stella"), admin=kw.get("admin", False),
        key_home=str(keys), os_by_name={name.lower(): os_name for name, _address, os_name in rows})


class PqLogin(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, self.root)
        self.work = self.root / "work"
        self.keys = self.root / "login-home"
        self.work.mkdir()
        self.keys.mkdir()

    def test_a_non_admin_run_names_its_own_post_quantum_key_and_no_config(self):
        argv, finish = ssh({"action": "run", "host": "amd-1", "command": "uptime"}, self.work, self.keys)
        self.assertIsNone(finish)
        self.assertEqual(argv[0], "/usr/bin/ssh")
        self.assertEqual(argv[-3:], ["--", "amd-1", broker_tools.job_command("run", JOB, 150, "uptime")])
        self.assertEqual(argv[argv.index("-F") + 1], "/dev/null")
        key = str(self.keys / ".ssh" / "nexus-ai-login" / "stella-pq")
        self.assertEqual(argv[argv.index("-i") + 1], key)
        self.assertEqual(argv[argv.index("-l") + 1], "stella")
        self.assertIn("-oIdentitiesOnly=yes", argv)
        self.assertIn("-oIdentityAgent=none", argv)
        self.assertIn("-oPKCS11Provider=none", argv)
        self.assertIn("-oStrictHostKeyChecking=yes", argv)
        self.assertIn("-oGlobalKnownHostsFile=/dev/null", argv)
        self.assertIn("-oPort=22", argv)
        self.assertIn("-oUserKnownHostsFile=" + str(self.keys / ".ssh" / "nova-fleet.known_hosts"), argv)
        self.assertIn("-oHostName=" + AMD, argv)
        self.assertNotIn("-l", argv[argv.index("--"):])
        joined = " ".join(argv)
        self.assertNotIn("rowan", joined)
        self.assertNotIn("IdentityFile", joined)
        self.assertFalse((self.keys / ".ssh").exists())

    def test_the_typed_host_stays_and_an_empty_address_sets_no_hostname(self):
        argv, _ = ssh({"action": "run", "host": AMD, "command": "uptime"}, self.work, self.keys)
        self.assertEqual(argv[-2], AMD)
        self.assertIn("-oHostName=" + AMD, argv)
        argv, _ = ssh({"action": "run", "host": "h", "command": "uptime"}, self.work, self.keys)
        self.assertEqual(argv[-2], "h")
        self.assertFalse(any(part.startswith("-oHostName=") for part in argv))

    def test_scp_sets_the_user_with_an_option_and_keeps_host_path(self):
        (self.work / "out.txt").write_text("x")
        argv, _ = ssh({"action": "copy_to", "host": "amd-1", "path": "out.txt", "remote": "/tmp/o"},
                      self.work, self.keys)
        self.assertEqual(argv[0], "/usr/bin/scp")
        self.assertEqual(argv[-1], "amd-1:/tmp/o")
        self.assertIn("-oUser=stella", argv)
        self.assertNotIn("-l", argv)
        self.assertEqual(argv[argv.index("-i") + 1], str(self.keys / ".ssh" / "nexus-ai-login" / "stella-pq"))
        self.assertIn("-oHostName=" + AMD, argv)

    def test_mkdir_uses_the_same_key_and_keeps_its_command(self):
        argv = broker_tools.mkdir_argv("amd-1", "/srv/it's here/f", ai="stella", key_home=str(self.keys),
                                       address=AMD)
        self.assertEqual(argv[-3:], ["--", "amd-1", "mkdir -p -- " + shlex.quote("/srv/it's here")])
        self.assertEqual(argv[argv.index("-i") + 1], str(self.keys / ".ssh" / "nexus-ai-login" / "stella-pq"))
        self.assertEqual(argv[argv.index("-l") + 1], "stella")
        self.assertIn("-oHostName=" + AMD, argv)
        plain = broker_tools.mkdir_argv("h", "/srv/it's here/f")
        self.assertEqual(plain[-3:], ["--", "h", "mkdir -p -- " + shlex.quote("/srv/it's here")])
        self.assertNotIn("-i", plain)
        self.assertNotIn("-F", plain)

    def test_hetzner_1_takes_the_ai_s_own_login(self):
        # hetzner-1 (ex-virtualgo) is a CI runner and AI worker machine since 2026-12-20
        argv, finish = ssh({"action": "run", "host": "hetzner-1", "command": "uptime"}, self.work, self.keys)
        self.assertIsNone(finish)
        self.assertEqual(argv[argv.index("-l") + 1], "stella")
        self.assertEqual(argv[argv.index("-i") + 1], str(self.keys / ".ssh" / "nexus-ai-login" / "stella-pq"))
        self.assertIn("-oHostName=hetzner-1.tailbd3740.ts.net", argv)

    def test_hosts_without_an_ai_shell_are_refused_and_darwin_is_not_the_old_key(self):
        refused = {
            "crash": "no AI shell login",
            "uptime": "no AI shell login",
            "git-mas": "no AI shell login",
            "git-robot": "no AI shell login",
            "web": "no AI shell login",
            "mail": "no AI shell login",
            "captain": "admin AI",
            "captain-ci": "admin AI",
            "mini-m5": "not on a post-quantum login yet",
            "macbook": "not on a post-quantum login yet",
        }
        for host, text in refused.items():
            with self.subTest(host=host):
                with self.assertRaises(ValueError) as caught:
                    ssh({"action": "run", "host": host, "command": "uptime"}, self.work, self.keys)
                self.assertIn(text, str(caught.exception))

    def test_the_admin_keeps_the_config_path(self):
        argv, _ = ssh({"action": "run", "host": "amd-1", "command": "uptime"}, self.work, self.keys,
                      admin=True)
        self.assertEqual(argv[-3:], ["--", "amd-1", broker_tools.job_command("run", JOB, 150, "uptime")])
        self.assertNotIn("-i", argv)
        self.assertNotIn("-l", argv)
        self.assertNotIn("-F", argv)
        self.assertNotIn("-oIdentitiesOnly=yes", argv)

    def test_an_ai_name_that_is_not_a_login_is_refused(self):
        for ai in ("Stella", "../stella", "stella/pq", "", "stella.pq", "a" * 64):
            with self.subTest(ai=ai):
                with self.assertRaises(ValueError):
                    ssh({"action": "run", "host": "amd-1", "command": "uptime"}, self.work, self.keys, ai=ai)

    def test_call_threads_the_key_and_a_darwin_refusal(self):
        seen = []

        async def runner(argv, cwd, timeout=None):
            seen.append(argv)
            return 0, f"nexus-job-exit {JOB} 0 0\n".encode(), False

        def rows(_registry):
            return [("amd-1", AMD, "linux")]

        with mock.patch("sys.stderr"), mock.patch.object(broker_tools, "fleet_rows", rows), \
                mock.patch.object(broker_tools, "this_machine", lambda host: False):
            result = asyncio.run(broker_tools.call(
                "nexus_ssh", {"action": "run", "host": "amd-1", "command": "uptime"},
                ai="johnny", home=str(self.work), registry=("/v",), runner=runner, key_home=str(self.keys)))
        self.assertFalse(result["isError"], result)
        self.assertEqual(seen[0][seen[0].index("-i") + 1],
                         str(self.keys / ".ssh" / "nexus-ai-login" / "johnny-pq"))
        self.assertEqual(seen[0][seen[0].index("-l") + 1], "johnny")
        seen.clear()

        def darwin(_registry):
            return [("mini-m5", "mini-m5.tailbd3740.ts.net", "darwin")]

        with mock.patch("sys.stderr"), mock.patch.object(broker_tools, "fleet_rows", darwin), \
                mock.patch.object(broker_tools, "this_machine", lambda host: False):
            result = asyncio.run(broker_tools.call(
                "nexus_ssh", {"action": "run", "host": "mini-m5", "command": "uptime"},
                ai="johnny", home=str(self.work), registry=("/v",), runner=runner, key_home=str(self.keys)))
        self.assertTrue(result["isError"])
        self.assertIn("not on a post-quantum login yet", result["content"][0]["text"])
        self.assertEqual(seen, [])

        with mock.patch("sys.stderr"), mock.patch.object(broker_tools, "fleet_rows", rows), \
                mock.patch.object(broker_tools, "this_machine", lambda host: False):
            result = asyncio.run(broker_tools.call(
                "nexus_ssh", {"action": "run", "host": "amd-1", "command": "uptime"},
                ai="rowan", home=str(self.work), registry=("/v",), runner=runner, key_home=str(self.keys),
                admin=True))
        self.assertFalse(result["isError"], result)
        self.assertNotIn("-i", seen[0])
        self.assertNotIn("-F", seen[0])

    def test_ai_login_is_found_in_a_source_tree_and_in_an_installed_build(self):
        # 2026-12-17, build e6fcb47a: the loader looked only at <here>.parents[3]/policy, which in an installed build is
        # drivers/rpc/lib/policy, so every non-admin AI's nexus_ssh failed. The build ships the file under
        # drivers/source/policy.
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            build = Path(tmp) / "build"
            here = build / "drivers" / "rpc" / "lib" / "python3.13" / "site-packages" / "nexus_rpc" / "broker_tools.py"
            here.parent.mkdir(parents=True)
            self.assertIsNone(broker_tools.ai_login_path(here))
            shipped = build / "drivers" / "source" / "policy" / "ai_login.py"
            shipped.parent.mkdir(parents=True)
            shipped.write_text("X = 1\n")
            self.assertEqual(broker_tools.ai_login_path(here), shipped)
            repo = Path(tmp) / "repo"
            src = repo / "drivers" / "rpc" / "nexus_rpc" / "broker_tools.py"
            src.parent.mkdir(parents=True)
            (repo / "policy").mkdir()
            (repo / "policy" / "ai_login.py").write_text("X = 2\n")
            self.assertEqual(broker_tools.ai_login_path(src), repo / "policy" / "ai_login.py")

    def test_the_policy_module_names_the_same_hosts(self):
        rules = broker_tools._ai_login()
        self.assertEqual(rules.AI_LOGINS_NEVER, frozenset({
            "crash", "uptime", "git-mas", "git-robot", "web", "mail"}))
        self.assertEqual(rules.AI_LOGINS_SUDO_ONLY, frozenset({"captain", "captain-ci"}))
        text = Path(broker_tools.__file__).resolve().parents[3].joinpath("policy", "nexus_policy.py").read_text()
        self.assertIn("from ai_login import", text)
        self.assertIn("AI_LOGINS_NEVER", text)
