"""The fleet walk (nexus_rpc.fleet_walk; nexus_ssh hosts and host) and nexus_ssh reaching every machine by its registry
name, fail-closed (broker_tools.ssh_argv, fleet_key, call_env): no ssh config, nexus's fleet key alone, no agent, no
forwarding. No real time, socket, network or outside service: the registry rows, tailscale's answer and the clock are
fakes given to the code."""
import asyncio
import json
import os
import shutil
import stat
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import broker_tools, fleet_walk

KEY = "/srv/.nexus/server/fleet-ssh/key"


def item(name, os_="linux", arch="amd64", cores=16, roles="bench,runner", user="nova", note=""):
    return {"kind": "machine", "fields": {"name": name, "address": f"{name}.tailbd3740.ts.net", "user": user, "os": os_,
                                          "arch": arch, "cores": cores, "roles": roles, "note": note}}


# The fleet as the registry has it, one of each kind: a Linux bench, a Mac bench, the WSL host, a managed host, the
# macbook with its POLICY, and the server.
ITEMS = [
    item("amd-1", note="mini-PC 1 of 3: AMD Ryzen 7 255 8C/16T, 30 GB, 1 TB NVMe, Ubuntu 26.04.1"),
    item("mini-m5", os_="darwin", arch="arm64", cores=18, user="glenn",
         note="Rowan 10-19: Mac bench; reserved for rocketnet macOS hardening. Inky secondary target."),
    item("captain", cores=64, roles="", note="Windows 11 Threadripper 2990WX 32C/64T, WSL2 Ubuntu 24.04.5 as nova (54 GB to WSL)"),
    item("git-robot", cores=2, roles="", note="managed host only, never work, never in the sprint or CI: the git server. "
                                              "volume 107750668 (100 GB) at /srv/git"),
    item("macbook", os_="darwin", arch="arm64", cores=18, user="glenn",
         note="Glenn's MacBook Pro M5 Max 18C 128 GB, macOS 27.3. POLICY (Glenn 2026-12-02): 'The macbook is a precious "
              "m5 max w 128GB resource for inky coding and testing.' So runner_scopes stay EMPTY."),
    item("studio", os_="darwin", arch="arm64", cores=32, user="glenn", roles="bench,services", note="the server"),
]
MACHINES = fleet_walk.machines_of(ITEMS)


def tailscale_json(offline=()):
    peers = {}
    for m in MACHINES:
        if m.name == "studio":
            continue
        peers[m.name] = {"HostName": m.name, "DNSName": m.address + ".", "Online": m.name not in offline,
                         "LastSeen": "2026-12-09T10:00:00Z" if m.name in offline else "0001-01-01T00:00:00Z"}
    return json.dumps({"Self": {"HostName": "studio", "DNSName": "studio.tailbd3740.ts.net.", "Online": True},
                       "Peer": peers}).encode()


def by_name(argv, prefix):
    return [a for a in argv if a.startswith(prefix)]


class FleetWalk(unittest.TestCase):
    def test_policy_is_read_from_the_registry_note(self):
        named = {m.name: m for m in MACHINES}
        for name in ("git-robot",):
            self.assertTrue(named[name].never_work)
            self.assertIn("never takes work", named[name].ssh_refusal())
            self.assertTrue(named[name].policy_line.startswith("never work: "))
        self.assertIsNone(named["macbook"].ssh_refusal())
        self.assertTrue(named["macbook"].policy_line.startswith("POLICY: "))
        self.assertIn("Mac bench", named["mini-m5"].policy_line)
        self.assertEqual(named["amd-1"].memory, "30 GB")
        self.assertEqual(named["captain"].memory, "54 GB")
        self.assertEqual(named["macbook"].memory, "128 GB")
        self.assertIsNone(named["git-robot"].memory, "a volume's size in parentheses is not memory")

    def test_names_resolve_by_name_ts_net_and_address(self):
        for host in ("amd-1", "AMD-1", "amd-1.", "amd-1.tailbd3740.ts.net"):
            self.assertEqual(fleet_walk.find(MACHINES, host).name, "amd-1", host)
        for host in ("amd-1.evil.example", "nope", "amd-1.a.b.ts.net", None):
            self.assertIsNone(fleet_walk.find(MACHINES, host), host)

    def test_tailscale_is_cached_a_short_while(self):
        calls = []

        def run():
            calls.append(1)
            return tailscale_json(offline=("captain",))

        with tempfile.TemporaryDirectory() as cache:
            table = fleet_walk.online_table(1000, cache, run=run)
            self.assertEqual(fleet_walk.online_of(fleet_walk.find(MACHINES, "captain"), table)[0], "offline")
            self.assertEqual(fleet_walk.online_of(fleet_walk.find(MACHINES, "amd-1"), table)[0], "online")
            self.assertEqual(fleet_walk.online_of(fleet_walk.find(MACHINES, "studio"), table)[0], "server")
            fleet_walk.online_table(1000 + fleet_walk.TAILSCALE_TTL - 1, cache, run=run)
            self.assertEqual(len(calls), 1, "read from the cache")
            fleet_walk.online_table(1000 + fleet_walk.TAILSCALE_TTL, cache, run=run)
            self.assertEqual(len(calls), 2, "read again once stale")
            self.assertEqual(stat.S_IMODE(os.stat(Path(cache) / "tailscale.json").st_mode), 0o600)
        self.assertIsNone(fleet_walk.online_table(0, None, run=lambda: b"not json"))

    def test_the_walk_lists_every_machine_and_what_may_run_there(self):
        table = fleet_walk.parse_tailscale(tailscale_json(offline=("captain",)))
        text = fleet_walk.render_hosts(MACHINES, table)
        for m in MACHINES:
            self.assertIn(f"\n{m.name}  {m.address}", text)
        block = lambda name: text.split(f"\n{name}  ")[1].split("\n\n")[0]  # noqa: E731
        self.assertIn("NEVER WORK", block("git-robot"))
        self.assertIn("nexus_ssh: no (never work)", block("git-robot"))
        self.assertIn("OFFLINE (last seen 2026-12-09T10:00:00Z)", block("captain"))
        self.assertIn("nexus_ssh: offline", block("captain"))
        self.assertIn("this nexus server", block("studio"))
        self.assertIn("nexus_ssh: no (this is the nexus server", block("studio"))
        self.assertIn("linux/amd64, 16 cores, 30 GB; roles: bench,runner", block("amd-1"))
        self.assertIn("nexus_ssh: yes", block("amd-1"))
        self.assertIn('nexus_ssh {"action":"run","host":"<name>","command":"uname -a"}', text)


def ssh_argv(host, action="run", online=None, **more):
    arguments = {"action": action, "host": host, **more}
    if action == "run":
        arguments = {"job": "0123456789abcdef", "command": "uname -a", **arguments}
    return broker_tools.ssh_argv(arguments, "/nonexistent", "/nonexistent", machines=MACHINES,
                                 local=lambda h: h.startswith("studio"), online=online, key=KEY, login_home="/home/srv")


class SshByName(unittest.TestCase):
    """Every name the walk shows works as nexus_ssh's host, reached the same way: the registry's address and user."""

    def test_each_kind_of_machine_is_reached_by_its_name(self):
        for host, address, user in (("amd-1", "amd-1.tailbd3740.ts.net", "nova"),        # a Linux bench
                                    ("mini-m5", "mini-m5.tailbd3740.ts.net", "glenn"),   # a Mac bench
                                    ("captain", "captain.tailbd3740.ts.net", "nova"),    # Windows' WSL
                                    ("macbook", "macbook.tailbd3740.ts.net", "glenn")):  # held by POLICY for agents only
            for given in (host, host.upper(), address):
                argv, _ = ssh_argv(given)
                self.assertEqual(argv[argv.index("--") + 1], host, given)
                self.assertEqual(by_name(argv, "-oHostName="), [f"-oHostName={address}"])
                self.assertEqual(by_name(argv, "-oUser="), [f"-oUser={user}"])
                self.assertIn("-oForwardAgent=no", argv)
                self.assertIn("-oClearAllForwardings=yes", argv)

    def test_a_copy_goes_by_the_name_too(self):
        root = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, root)
        (root / "f.txt").write_text("x")
        argv, _ = broker_tools.ssh_argv({"action": "copy_to", "host": "mini-m5.tailbd3740.ts.net", "path": "f.txt",
                                         "remote": "/tmp/f"}, root, root, machines=MACHINES, local=lambda h: False,
                                        key=KEY, login_home="/home/srv")
        self.assertEqual(argv[-1], "mini-m5:/tmp/f")
        self.assertIn("-oUser=glenn", argv)

    def test_refusals_name_the_reason_and_the_walk(self):
        with self.assertRaises(ValueError) as caught:
            ssh_argv("git-robot")
        self.assertIn("never takes work", str(caught.exception))
        self.assertIn('nexus_ssh {"action":"hosts"}', str(caught.exception))
        with self.assertRaises(ValueError) as caught:
            ssh_argv("studio")
        self.assertIn("this machine (the nexus server)", str(caught.exception))
        with self.assertRaises(ValueError) as caught:
            ssh_argv("captain", online=fleet_walk.parse_tailscale(tailscale_json(offline=("captain",))))
        self.assertIn("captain is offline (tailscale, last seen 2026-12-09T10:00:00Z)", str(caught.exception))
        self.assertIn('nexus_ssh {"action":"hosts"}', str(caught.exception))
        with self.assertRaises(ValueError) as caught:
            ssh_argv("elsewhere")
        self.assertIn("not a fleet machine", str(caught.exception))
        # Unknown online state (no tailscale) is tried, never refused.
        ssh_argv("captain", online=None)

    def test_online_state_is_read_only_with_the_servers_binding(self):
        self.assertIsNone(broker_tools.online_view(None, now=0, run=lambda: self.fail("tailscale ran")))
        self.assertIsNone(broker_tools.online_view(("/helper", "/elsewhere/store"), now=0,
                                                   run=lambda: self.fail("tailscale ran")))




class FailClosed(unittest.TestCase):
    """nexus_ssh never reads the login's ssh config, never offers another key, never uses or forwards an agent."""

    def test_every_call_reads_no_ssh_config_and_offers_the_fleet_key_alone(self):
        for action, more in (("run", {}), ("copy_from", {"path": "x", "remote": "/r"})):
            root = Path(tempfile.mkdtemp()).resolve()
            self.addCleanup(shutil.rmtree, root)
            argv, _ = ssh_argv("amd-1", action, **more) if action == "run" else broker_tools.ssh_argv(
                {"action": action, "host": "amd-1", **more}, root, root, machines=MACHINES, local=lambda h: False,
                key=KEY, login_home="/home/srv")
            options = argv[:argv.index("--")]
            self.assertEqual(options[options.index("-F") + 1], "/dev/null", "no ssh config at all")
            self.assertEqual(options[options.index("-i") + 1], KEY)
            for option in ("-oIdentitiesOnly=yes", "-oIdentityAgent=none", "-oForwardAgent=no", "-oForwardX11=no",
                           "-oClearAllForwardings=yes", "-oBatchMode=yes", "-oStrictHostKeyChecking=yes"):
                self.assertIn(option, options)
            self.assertFalse([o for o in options if "/.ssh/id_" in o or o.startswith("-A")])

    def test_a_copy_tos_folder_is_made_with_the_same_options(self):
        argv = ["/usr/bin/scp", "-q", "-F", "/dev/null", "-i", KEY, "--", "src", "amd-1:/r/x"]
        mkdir = broker_tools.mkdir_argv("amd-1", "/r/x", argv[2:argv.index("--")])
        self.assertEqual(mkdir[1:5], ["-F", "/dev/null", "-i", KEY])

    def test_no_key_no_call(self):
        with self.assertRaises(ValueError) as caught:
            broker_tools.ssh_argv({"action": "run", "host": "amd-1", "job": "0123456789abcdef", "command": "x"},
                                  "/x", "/x", machines=MACHINES, local=lambda h: False, key=None)
        self.assertIn("no fleet key", str(caught.exception))
        server = Path(tempfile.mkdtemp()).resolve() / ".nexus" / "server"
        self.addCleanup(shutil.rmtree, server.parents[1])
        (server / "nexus-config").mkdir(parents=True)
        (server / "vault" / "aurora").mkdir(parents=True)
        binding = ("/helper", str(server / "vault" / "aurora" / "slot"))
        with self.assertRaises(ValueError) as caught:
            broker_tools.fleet_key(binding)
        self.assertIn(f"{server}/fleet-ssh/key is missing", str(caught.exception))
        (server / "fleet-ssh").mkdir(mode=0o700)
        key = server / "fleet-ssh" / "key"
        key.write_text("k")
        key.chmod(0o644)
        with self.assertRaises(ValueError) as caught:
            broker_tools.fleet_key(binding)
        self.assertIn("mode 0600", str(caught.exception))
        key.chmod(0o600)
        self.assertEqual(broker_tools.fleet_key(binding), str(key))
        key.unlink()
        other = server / "elsewhere"
        other.write_text("k")
        other.chmod(0o600)
        key.symlink_to(other)
        with self.assertRaises(ValueError):
            broker_tools.fleet_key(binding)

    def test_no_ssh_agent_on_any_path(self):
        env = broker_tools.call_env({"SSH_AUTH_SOCK": "/tmp/agent.sock", "SSH_AGENT_PID": "9", "PATH": "/usr/bin"})
        self.assertNotIn("SSH_AUTH_SOCK", env)
        self.assertNotIn("SSH_AGENT_PID", env)
        self.assertEqual(env["PATH"], "/usr/bin")

    def test_this_machine_reads_no_ssh_config(self):
        with mock.patch.object(broker_tools.subprocess, "run", side_effect=AssertionError("ssh -G ran")):
            self.assertTrue(broker_tools.this_machine("localhost"))
            self.assertTrue(broker_tools.this_machine("127.0.0.1"))

    def test_a_call_without_the_servers_key_is_refused_before_ssh(self):
        async def runner(*args, **kwargs):
            raise AssertionError("ssh ran")

        def registry(context, arguments):
            items = [{"fields": {"name": "amd-1", "address": "amd-1.tailbd3740.ts.net", "user": "nova"}}]
            return {"isError": False, "content": [{"type": "text", "text": json.dumps({"items": items})}]}

        with tempfile.TemporaryDirectory() as home, mock.patch("sys.stderr"), \
                mock.patch.object(broker_tools.registry_tool, "call", registry), \
                mock.patch.object(broker_tools, "this_machine", lambda host: False), \
                mock.patch.object(broker_tools, "server_root", lambda registry: Path(home) / "srv"):
            result = asyncio.run(broker_tools.call("nexus_ssh", {"action": "run", "host": "amd-1", "command": "x"},
                                                   ai="stella", home=home, registry=("/v", "/s"), runner=runner))
        self.assertTrue(result["isError"])
        self.assertIn("no fleet key", result["content"][0]["text"])


class Walk(unittest.TestCase):
    def call(self, arguments):
        with mock.patch("sys.stderr"):
            return asyncio.run(broker_tools.walk(arguments, ai="aurora", registry=None, machines=MACHINES,
                                                 online=fleet_walk.parse_tailscale(tailscale_json(offline=("captain",))),
                                                 local=lambda h: h.startswith("studio")))

    def test_hosts_and_host_through_nexus_ssh(self):
        walk = self.call({"action": "hosts"})["content"][0]["text"]
        self.assertIn("studio  studio.tailbd3740.ts.net  this nexus server", walk)
        self.assertIn('nexus_ssh {"action":"run","host":"<name>","command":"uname -a"}', walk)
        detail = self.call({"action": "host", "host": "macbook"})["content"][0]["text"]
        self.assertIn("note: Glenn's MacBook Pro M5 Max", detail)
        self.assertIn("nexus_ssh: yes", detail)
        self.assertTrue(self.call({"action": "host", "host": "nope"})["isError"])
        self.assertTrue(self.call({"action": "host", "host": "a\nb"})["isError"])

    def test_the_schema_takes_hosts_without_a_host(self):
        schema = json.loads(Path(broker_tools.__file__).with_name("tools.json").read_text())["nexus_ssh"]["inputSchema"]
        self.assertEqual(schema["required"], ["action"])
        self.assertIn("hosts", schema["properties"]["action"]["enum"])


if __name__ == "__main__":
    unittest.main()
