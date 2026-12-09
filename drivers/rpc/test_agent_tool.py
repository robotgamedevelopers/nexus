"""nexus_agent (nexus_rpc.agent_tool, agent_run) and the fleet walk (fleet_walk), and nexus_ssh reaching every machine
by its registry name (broker_tools.ssh_argv). No real time, socket, network or outside service: the registry rows,
tailscale's answer, ssh, the CLIs and the clock are fakes given to the code; the run scripts run under /bin/sh in a
temporary directory with a stand-in CLI."""
import asyncio
import io
import json
import os
import shutil
import stat
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import agent_run, agent_tool, broker_tools, fleet_walk

TOKEN = "sk-ant-oat01-THIS-IS-THE-SECRET-TOKEN-0123456789"
REFRESH = "rt-THE-LONG-LIVED-REFRESH-TOKEN-abcdefghijklmnop"
ACCESS = "at-THE-SHORT-ACCESS-TOKEN-abcdefghijklmnopqrstuv"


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
            self.assertIn("never takes work", named[name].agent_refusal())
            self.assertIn("never takes work", named[name].ssh_refusal())
            self.assertTrue(named[name].policy_line.startswith("never work: "))
        self.assertIsNone(named["macbook"].ssh_refusal())
        self.assertIn("inky", named["macbook"].agent_refusal())
        self.assertTrue(named["macbook"].policy_line.startswith("POLICY: "))
        self.assertIn("Mac bench", named["mini-m5"].policy_line)
        self.assertIsNone(named["mini-m5"].agent_refusal())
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
        text = fleet_walk.render_hosts(MACHINES, table, agent_harnesses=lambda m, s: ["claude", "codex"])
        for m in MACHINES:
            self.assertIn(f"\n{m.name}  {m.address}", text)
        block = lambda name: text.split(f"\n{name}  ")[1].split("\n\n")[0]  # noqa: E731
        self.assertIn("NEVER WORK", block("git-robot"))
        self.assertIn("nexus_ssh: no (never work); nexus_agent: no (never work)", block("git-robot"))
        self.assertIn("OFFLINE (last seen 2026-12-09T10:00:00Z)", block("captain"))
        self.assertIn("nexus_ssh: offline", block("captain"))
        self.assertIn("this nexus server", block("studio"))
        self.assertIn("nexus_ssh: no (this is the nexus server", block("studio"))
        self.assertIn("linux/amd64, 16 cores, 30 GB; roles: bench,runner", block("amd-1"))
        self.assertIn("nexus_ssh: yes; nexus_agent: yes: claude, codex", block("amd-1"))
        self.assertIn('nexus_ssh {"action":"run","host":"<name>","command":"uname -a"}', text)

    def test_cli_probe_lines(self):
        clis = fleet_walk.parse_clis("nexus-cli claude /home/nova/.local/bin/claude\nnexus-cli codex none\nnoise\n")
        self.assertEqual(clis, {"claude": "/home/nova/.local/bin/claude", "codex": None})


def ssh_argv(host, action="run", online=None, **more):
    arguments = {"action": action, "host": host, **more}
    if action == "run":
        arguments = {"job": "0123456789abcdef", "command": "uname -a", **arguments}
    return broker_tools.ssh_argv(arguments, "/nonexistent", "/nonexistent", machines=MACHINES,
                                 local=lambda h: h.startswith("studio"), online=online)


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
                                         "remote": "/tmp/f"}, root, root, machines=MACHINES, local=lambda h: False)
        self.assertEqual(argv[-1], "mini-m5:/tmp/f")
        self.assertIn("-oUser=glenn", argv)

    def test_refusals_name_the_reason_and_the_walk(self):
        with self.assertRaises(ValueError) as caught:
            ssh_argv("git-robot")
        self.assertIn("never takes work", str(caught.exception))
        self.assertIn('nexus_agent {"action":"hosts"}', str(caught.exception))
        with self.assertRaises(ValueError) as caught:
            ssh_argv("studio")
        self.assertIn("this machine (the nexus server)", str(caught.exception))
        with self.assertRaises(ValueError) as caught:
            ssh_argv("captain", online=fleet_walk.parse_tailscale(tailscale_json(offline=("captain",))))
        self.assertIn("captain is offline (tailscale, last seen 2026-12-09T10:00:00Z)", str(caught.exception))
        self.assertIn('nexus_agent {"action":"hosts"}', str(caught.exception))
        with self.assertRaises(ValueError) as caught:
            ssh_argv("elsewhere")
        self.assertIn("not a fleet machine", str(caught.exception))
        # Unknown online state (no tailscale) is tried, never refused.
        ssh_argv("captain", online=None)

    def test_online_state_is_read_only_with_the_servers_binding(self):
        self.assertIsNone(broker_tools.online_view(None, now=0, run=lambda: self.fail("tailscale ran")))
        self.assertIsNone(broker_tools.online_view(("/helper", "/elsewhere/store"), now=0,
                                                   run=lambda: self.fail("tailscale ran")))


class Server:
    """A server directory: nexus-config, catalogs and account logins, as the server keeps them."""

    def __init__(self, test):
        self.root = Path(tempfile.mkdtemp()).resolve() / ".nexus" / "server"
        test.addCleanup(shutil.rmtree, self.root.parents[1])
        cfg = self.root / "nexus-config"
        cfg.mkdir(parents=True)
        (cfg / "ais.json").write_text(json.dumps({"version": 1, "ais": [
            {"name": "rowan", "admin": True, "accounts": ["personal", "claude-main"], "default": "personal"},
            {"name": "aurora", "accounts": ["muse-main"], "default": "muse-main"},
            {"name": "stella", "accounts": ["codex-space"], "default": "codex-space"}]}))
        (cfg / "accounts.json").write_text(json.dumps({"accounts": [
            {"name": "claude-main", "provider": "claude", "email": "r@example.com"},
            {"name": "personal", "provider": "claude", "email": "p@example.com"},
            {"name": "codex-main", "provider": "codex"}, {"name": "codex-space", "provider": "codex"},
            {"name": "muse-main", "provider": "muse"}, {"name": "grok-main", "provider": "grok"}]}))
        self.catalog("personal", "claude", {"order": ["opus", "sonnet"], "models": {
            "opus": ["low", "medium", "high", "xhigh", "max"], "sonnet": ["low", "high"]},
            "resolved": {"opus": "claude-opus-5-5", "sonnet": "claude-sonnet-5-5"}})
        self.catalog("claude-main", "claude", {"order": ["opus"], "models": {"opus": ["high"]},
                                               "resolved": {"opus": "claude-opus-5-5"}})
        self.catalog("muse-main", "muse", {"order": ["muse-wonder-1.0", "muse-spark-1.3"], "models": {
            "muse-wonder-1.0": ["low", "medium", "high"], "muse-spark-1.3": ["minimal", "medium"]}})
        self.catalog("codex-space", "codex", {"order": ["gpt-6.2-sol"], "models": {"gpt-6.2-sol": ["low", "high"],
                                                                                   "tiny": []}})
        login = self.root / "harness" / "muse" / "muse-main" / ".config" / "muse"
        login.mkdir(parents=True)
        (login / "auth.json").write_text(json.dumps({"providers": {"meta": {
            "mechanism": "oauth", "access_token": ACCESS, "refresh_token": REFRESH}}}))
        (self.root / "accounts" / "claude-main").mkdir(parents=True)
        (self.root / "accounts" / "claude-main" / "oauth-token").write_text(TOKEN + "\n")

    def catalog(self, account, provider, data):
        folder = self.root / "catalogs" / "accounts" / account
        folder.mkdir(parents=True, exist_ok=True)
        (folder / f"{provider}.json").write_text(json.dumps(data))


class Fakes:
    def __init__(self, server, *, wall="/fake/nexus-sandbox", offline=(), clock=None, unprovisioned=(),
                 launch_fails=False):
        self.launched = []
        self.recovering = []
        self.probes = []
        self.ids = iter(f"a-{i:012x}" for i in range(1, 100))
        self.clock = clock or [1000.0]
        self.unprovisioned = set(unprovisioned)

        def launch(run_dir):
            if launch_fails:
                raise ValueError("The child's supervisor could not start.")
            self.launched.append(run_dir)

        self.env = agent_tool.Env(
            server_root=server.root, machines=lambda: MACHINES,
            online=lambda: fleet_walk.parse_tailscale(tailscale_json(offline=offline)),
            this_machine=lambda name: name == "studio", which=lambda p: f"/opt/bin/{p}",
            launch=launch, now=lambda: self.clock[0], wall=lambda: wall,
            probe=self.probe, recover=self.recovering.append,
            new_id=lambda: next(self.ids),
            agent_ssh=lambda m, ai: ["/usr/bin/ssh", "-F", "/srv/fleet-agent/config", "-T",
                                     f"-oHostName={m.address}", f"-oUser={agent_tool.agent_login(ai)}", "--", m.name])

    def probe(self, argv):
        self.probes.append(argv)
        host, user = argv[-2], next(a for a in argv if a.startswith("-oUser="))[len("-oUser="):]
        if "nexus-agent-user" in argv[-1]:
            if host in self.unprovisioned:
                return 255, b"Permission denied (publickey)."
            return 0, f"nexus-agent-user {user} 700\n".encode()
        return 0, b"nexus-cli claude /home/nxa/.local/bin/claude\nnexus-cli muse none\n"


def call(arguments, fakes, ai="rowan", home=None, admin=True, cache=None):
    binding = agent_tool.Binding(ai=ai, home=home, admin=admin)
    with mock.patch("sys.stderr"):
        return agent_tool.call_sync(arguments, binding, fakes.env, cache)


def text(answer):
    return answer["content"][0]["text"]


class Plan(unittest.TestCase):
    def setUp(self):
        self.server = Server(self)
        self.fakes = Fakes(self.server)
        self.work = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, self.work)

    def spawn(self, ai="rowan", admin=True, home=None, **arguments):
        base = {"action": "spawn", "harness": "claude", "model": "opus", "effort": "high", "prompt": "do it",
                "cwd": str(self.work)}
        return call({**base, **arguments}, self.fakes, ai=ai, admin=admin, home=home)

    def test_the_receipt_states_what_was_resolved(self):
        answer = self.spawn(host="amd-1", cwd="~/work")
        self.assertFalse(answer["isError"], text(answer))
        receipt = text(answer)
        for line in ("Spawned child a-000000000001.", "harness: claude", "model: opus -> claude-opus-5-5",
                     "effort: high", "account: personal (ais.json default for rowan)",
                     "host: amd-1 (amd-1.tailbd3740.ts.net, user nxa-rowan)", "cwd: ~/work", "time limit: none"):
            self.assertIn(line, receipt)
        run_dir = self.server.root / "agents" / "rowan" / "a-000000000001"
        self.assertEqual(self.fakes.launched, [run_dir])
        record = json.loads((run_dir / "record.json").read_text())
        self.assertEqual(record["argv"][:5], ["claude", "-p", "--model", "claude-opus-5-5", "--effort"])
        self.assertEqual(record["ssh_argv"][-2:], ["--", "amd-1"])
        self.assertIn("-oHostName=amd-1.tailbd3740.ts.net", record["ssh_argv"])
        self.assertIn("-oUser=nxa-rowan", record["ssh_argv"], "the AI's own login, never nexus_ssh's")
        self.assertEqual(record["ssh_argv"][1:3], ["-F", "/srv/fleet-agent/config"])
        self.assertEqual(stat.S_IMODE(run_dir.stat().st_mode), 0o700)
        self.assertEqual(stat.S_IMODE((run_dir / "prompt.txt").stat().st_mode), 0o600)
        self.assertNotIn(TOKEN, json.dumps(record))

    def test_a_model_or_effort_that_does_not_resolve_is_refused_with_the_choices(self):
        answer = self.spawn(model="gpt-4")
        self.assertTrue(answer["isError"])
        self.assertIn("opus (claude-opus-5-5); sonnet (claude-sonnet-5-5)", text(answer))
        answer = self.spawn(model="claude-sonnet-5-5", effort="max")
        self.assertIn("effort 'max' is not one of sonnet's: low, high", text(answer))
        answer = self.spawn(model="claude-sonnet-5-5", effort="low")
        self.assertIn("model: sonnet -> claude-sonnet-5-5", text(answer))
        self.assertEqual(self.fakes.launched[-1].name, "a-000000000001")

    def test_a_model_without_tiers_takes_effort_none(self):
        stella = dict(ai="stella", admin=False, home=str(self.work), harness="codex")
        self.assertIn('give effort "none"', text(self.spawn(model="tiny", effort="high", **stella)))
        answer = self.spawn(model="tiny", effort="none", host="amd-1", **stella)
        self.assertIn("effort: none (the model has no effort tiers)", text(answer))
        record = json.loads((self.server.root / "agents" / "stella" / "a-000000000001" / "record.json").read_text())
        self.assertFalse(any("model_reasoning_effort" in a for a in record["argv"]))

    def test_no_catalog_means_no_guess(self):
        answer = self.spawn(harness="codex", effort="high", model="gpt-6.2-sol", account="codex-main")
        self.assertIn("no model catalog for the account codex-main", text(answer))

    def test_a_non_admin_uses_only_its_granted_accounts(self):
        aurora = dict(ai="aurora", admin=False, home=str(self.work))
        self.assertIn("ais.json grants you no claude account", text(self.spawn(**aurora)))
        answer = self.spawn(harness="muse", model="muse-spark-1.3", effort="medium", account="codex-space", **aurora)
        self.assertIn("You may not use the account 'codex-space'", text(answer))
        answer = self.spawn(harness="muse", model="muse-spark-1.3", effort="medium", host="amd-1", **aurora)
        self.assertIn("account: muse-main (ais.json default for aurora)", text(answer))
        self.assertIn("model: muse-spark-1.3", text(answer))
        # The admin may name any account of the server, and is told it is the admin's grant.
        answer = self.spawn(harness="codex", model="gpt-6.2-sol", effort="low", account="codex-space", host="amd-1")
        self.assertIn("account: codex-space (a server account; rowan is the admin)", text(answer))

    def test_hosts_that_take_no_child(self):
        self.assertIn("never takes work", text(self.spawn(host="git-robot")))
        self.assertIn("held by its registry POLICY", text(self.spawn(host="macbook")))
        self.assertIn("not a fleet machine", text(self.spawn(host="elsewhere")))
        for kind in ("grok", "antigravity"):
            answer = self.spawn(harness=kind, host="amd-1")
            self.assertIn(f"{kind} runs on the server only", text(answer))
        offline = Fakes(self.server, offline=("captain",))
        answer = call({"action": "spawn", "harness": "claude", "model": "opus", "effort": "high", "prompt": "p",
                       "host": "captain"}, offline)
        self.assertIn("captain is offline", text(answer))
        self.assertEqual(self.fakes.launched, [])

    def test_the_server_by_name_or_word(self):
        for host in ("server", "local", "studio"):
            answer = self.spawn(host=host)
            self.assertFalse(answer["isError"], text(answer))
            self.assertIn("host: the nexus server", text(answer))
        record = json.loads((self.server.root / "agents" / "rowan" / "a-000000000001" / "record.json").read_text())
        self.assertEqual(record["argv"][0], "/opt/bin/claude")
        self.assertNotIn("wall", record, "the admin's child is not walled")

    def test_a_walled_ais_child_on_the_server_stays_in_its_walls(self):
        aurora = dict(ai="aurora", admin=False, harness="muse", model="muse-spark-1.3", effort="medium")
        outside = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, outside)
        answer = self.spawn(home=str(self.work), cwd=str(outside), **aurora)
        self.assertIn("inside your own work directory", text(answer))
        answer = self.spawn(home=str(self.work), **aurora)
        self.assertIn("inside nexus-sandbox", text(answer))
        record = json.loads((self.server.root / "agents" / "aurora" / "a-000000000001" / "record.json").read_text())
        self.assertEqual(record["wall"], "/fake/nexus-sandbox")
        unwalled = Fakes(self.server, wall=None)
        answer = call({"action": "spawn", "harness": "muse", "model": "muse-spark-1.3", "effort": "medium",
                       "prompt": "p", "cwd": str(self.work)}, unwalled, ai="aurora", admin=False, home=str(self.work))
        self.assertIn("has no nexus-sandbox", text(answer))

    def test_a_limit_is_whole_seconds(self):
        self.assertIn("limitSeconds is a whole number", text(self.spawn(limitSeconds=0)))
        self.assertIn("time limit: 600 s", text(self.spawn(limitSeconds=600)))

    def test_an_unknown_field_or_action(self):
        self.assertIn("not timeoutSeconds", text(call({"action": "list", "timeoutSeconds": 3}, self.fakes)))
        self.assertIn("The action is spawn", text(call({"action": "go"}, self.fakes)))

    def test_status_result_cancel_list(self):
        self.spawn(host="amd-1")
        run_dir = self.server.root / "agents" / "rowan" / "a-000000000001"
        self.assertIn("a-000000000001  starting  claude claude-opus-5-5 effort high  on amd-1",
                      text(call({"action": "list"}, self.fakes)))
        self.assertIn("no result yet", text(call({"action": "result", "id": "a-000000000001"}, self.fakes)))
        self.assertIn("Cancel asked", text(call({"action": "cancel", "id": "a-000000000001"}, self.fakes)))
        self.assertTrue((run_dir / "cancel").exists())
        self.assertIn("You have no child a-0000000000ff", text(call({"action": "status", "id": "a-0000000000ff"},
                                                                    self.fakes)))
        self.assertIn("Give id", text(call({"action": "status", "id": "../x"}, self.fakes)))
        # The child ran and reported another model than asked: status says so.
        (run_dir / "transcript.jsonl").write_text(
            json.dumps({"type": "system", "model": "claude-haiku-5-5"}) + "\n"
            + json.dumps({"type": "result", "result": "all done"}) + "\n")
        agent_run.write_json(run_dir / "state.json", {"phase": "done", "outcome": "finished", "cleaned": True,
                                                      "model_reported": "claude-haiku-5-5", "started": 1000, "ended": 1060,
                                                      "exit": 0})
        status = text(call({"action": "status", "id": "a-000000000001"}, self.fakes))
        self.assertIn("Child a-000000000001: finished", status)
        self.assertIn("model the harness reported: claude-haiku-5-5  WARNING: not the model asked", status)
        self.assertIn("its private home and credential: removed", status)
        home = Path(tempfile.mkdtemp()).resolve()
        self.addCleanup(shutil.rmtree, home)
        answer = call({"action": "result", "id": "a-000000000001"}, self.fakes, home=str(home))
        self.assertIn("Final answer:\nall done", text(answer))
        self.assertIn('{"type": "result", "result": "all done"}', text(answer), "the output is in the answer")
        self.assertEqual(list(home.iterdir()), [], "nothing is written into the AI's home")
        self.assertIn("already ended: finished", text(call({"action": "cancel", "id": "a-000000000001"}, self.fakes)))
        # Another AI never sees it.
        self.assertIn("You have no child", text(call({"action": "status", "id": "a-000000000001"}, self.fakes,
                                                     ai="stella")))

    def test_hosts_and_host(self):
        walk = text(call({"action": "hosts"}, self.fakes, ai="aurora", admin=False, home=str(self.work)))
        self.assertIn("nexus_agent: yes: muse", walk.split("\namd-1  ")[1].split("\n\n")[0])
        self.assertIn("nexus_agent: no (never work)", walk.split("\ngit-robot  ")[1].split("\n\n")[0])
        cli_probes = lambda: [a for a in self.fakes.probes if "nexus-cli" in a[-1]]  # noqa: E731
        with tempfile.TemporaryDirectory() as cache:
            self.fakes.env.cache = cache
            detail = text(call({"action": "host", "host": "amd-1"}, self.fakes, cache=cache))
            self.assertIn("harness CLIs installed: claude (/home/nxa/.local/bin/claude)", detail)
            self.assertIn("note: mini-PC 1 of 3", detail)
            self.assertEqual(len(cli_probes()), 1)
            self.assertIn("-oUser=nxa-rowan", cli_probes()[0], "asked as the AI's own login there")
            before = len(self.fakes.probes)
            call({"action": "host", "host": "amd-1"}, self.fakes, cache=cache)
            self.assertEqual(len(self.fakes.probes), before, "cached, the login's probe too")
            detail = text(call({"action": "host", "host": "git-robot"}, self.fakes, cache=cache))
            self.assertIn("not asked (the machine never takes work)", detail)
            self.assertEqual(len(cli_probes()), 1)
        self.assertIn("Give host", text(call({"action": "host", "host": "nope"}, self.fakes)))


class FakeChild:
    def __init__(self, out=b"", err=b"", code=0, polls=2):
        self.stdout, self.stderr = io.BytesIO(out), io.BytesIO(err)
        self.code, self.polls, self.pid = code, polls, 4242

    def poll(self):
        if self.polls <= 0:
            return self.code
        self.polls -= 1
        return None


class Supervisor(unittest.TestCase):
    """agent_run.supervise with every outside thing faked: the run's lifecycle (models/AgentRun.tla)."""

    def setUp(self):
        self.server = Server(self)
        self.fakes = Fakes(self.server)
        answer = call({"action": "spawn", "harness": "claude", "model": "opus", "effort": "high", "prompt": "the task",
                       "host": "amd-1", "account": "claude-main"}, self.fakes)
        self.assertFalse(answer["isError"], text(answer))
        self.run_dir = self.fakes.launched[0]
        self.shells = []
        self.clean_ok = True
        self.place_ok = True
        self.clock = [2000.0]

    def shell(self, argv, data, timeout):
        self.shells.append((argv, data))
        command = argv[-1] if argv[0] == "/usr/bin/ssh" else " ".join(argv)
        if "nexus-agent-placed" in command:
            return (0, b"nexus-agent-placed\n") if self.place_ok else (0, b"nexus-agent-refused disk full " + TOKEN.encode())
        if "nexus-agent-clean" in command:
            return (0, b"nexus-agent-clean\n") if self.clean_ok else (255, b"ssh: connect timed out")
        raise AssertionError(command)

    def deps(self, child):
        def now():
            self.clock[0] += 1
            return self.clock[0]
        return agent_run.Deps(now=now, sleep=lambda s: None, start=lambda argv, env, cwd: self.started(argv, env, child),
                              ssh=self.shell, credential=lambda record: agent_tool.read_credential(
                                  record, self.server.root), pid=99)

    def started(self, argv, env, child):
        self.argv, self.env = argv, env
        return child

    def state(self):
        return agent_run.read_json(self.run_dir / "state.json")

    def test_a_child_that_finishes_is_done_only_once_clean(self):
        out = (json.dumps({"type": "system", "model": "claude-opus-5-5"}) + "\n" +
               json.dumps({"type": "result", "result": f"done; the token was {TOKEN}"}) + "\n").encode()
        state = agent_run.supervise(self.run_dir, self.deps(FakeChild(out=out, err=f"warn {TOKEN}\n".encode())))
        self.assertEqual((state["phase"], state["outcome"], state["cleaned"], state["exit"]), ("done", "finished", True, 0))
        self.assertEqual(state["model_reported"], "claude-opus-5-5")
        transcript = (self.run_dir / "transcript.jsonl").read_text()
        self.assertNotIn(TOKEN, transcript)
        self.assertIn("[redacted]", transcript)
        self.assertNotIn(TOKEN, (self.run_dir / "stderr.log").read_text())
        self.assertNotIn(TOKEN, json.dumps(state))
        # The token went only into the placing ssh's stdin, never an argument; the child's ssh has no agent.
        placed = [data for argv, data in self.shells if data is not None and TOKEN.encode() in data]
        self.assertEqual(len(placed), 1)
        self.assertFalse(any(TOKEN in " ".join(argv) for argv, _ in self.shells))
        self.assertNotIn(TOKEN, " ".join(self.argv))
        self.assertNotIn("SSH_AUTH_SOCK", self.env)
        self.assertEqual(self.argv[:3], ["/usr/bin/ssh", "-F", "/srv/fleet-agent/config"])
        self.assertIn("-oUser=nxa-rowan", self.argv)
        self.assertIn("\"$HOME/.nexus-agents\" a-000000000001 '~' claude - --", self.argv[-1])
        self.assertTrue(any("nexus-agent-clean" in argv[-1] for argv, _ in self.shells), "cleaned on the machine")
        answer = call({"action": "result", "id": self.run_dir.name}, self.fakes)
        self.assertIn("done; the token was [redacted]", text(answer))

    def test_a_failing_child_is_failed_and_cleaned(self):
        state = agent_run.supervise(self.run_dir, self.deps(FakeChild(code=3)))
        self.assertEqual((state["phase"], state["outcome"], state["cleaned"]), ("done", "failed", True))
        self.assertIn("exited 3", state["detail"])

    def test_cancel_ends_it_and_cleans(self):
        (self.run_dir / "cancel").touch()
        state = agent_run.supervise(self.run_dir, self.deps(FakeChild(polls=10 ** 6)))
        self.assertEqual((state["phase"], state["outcome"], state["cleaned"]), ("done", "cancelled", True))

    def test_cancel_while_running(self):
        child = FakeChild(polls=10 ** 6)
        original = child.poll

        def poll():
            if child.polls == 10 ** 6 - 3:
                (self.run_dir / "cancel").touch()
            return original()
        child.poll = poll
        with mock.patch.object(agent_run.os, "killpg"):
            state = agent_run.supervise(self.run_dir, self.deps(child))
        self.assertEqual((state["outcome"], state["phase"], state["cleaned"]), ("cancelled", "done", True))

    def test_its_own_limit_ends_it_timed_out_and_cleans(self):
        record = json.loads((self.run_dir / "record.json").read_text())
        record.update(timeout_seconds=30, deadline=self.clock[0] + 30)
        agent_run.write_json(self.run_dir / "record.json", record)
        with mock.patch.object(agent_run.os, "killpg"):
            state = agent_run.supervise(self.run_dir, self.deps(FakeChild(polls=10 ** 6)))
        self.assertEqual((state["outcome"], state["phase"], state["cleaned"]), ("timed-out", "done", True))
        self.assertIn("timed out after 30 s (the limit, from spawn), killed", state["detail"])

    def test_an_error_placing_it_is_failed_cleaned_and_redacted(self):
        self.place_ok = False
        state = agent_run.supervise(self.run_dir, self.deps(FakeChild()))
        self.assertEqual((state["outcome"], state["phase"], state["cleaned"]), ("failed", "done", True))
        self.assertNotIn(TOKEN, json.dumps(state))
        self.assertIn("could not be made on amd-1", state["detail"])

    def test_an_unreachable_cleanup_is_never_done_and_is_tried_again(self):
        self.clean_ok = False
        state = agent_run.supervise(self.run_dir, self.deps(FakeChild()))
        self.assertEqual((state["phase"], state["outcome"], state["cleaned"]), ("cleaning", "finished", False))
        self.assertIn("cleanup could not reach amd-1 yet", state["detail"])
        self.clean_ok = True
        state = agent_run.recover(self.run_dir, self.deps(None))
        self.assertEqual((state["phase"], state["outcome"], state["cleaned"]), ("done", "finished", True))

    def test_a_lost_supervisor_is_recovered_failed_and_cleaned(self):
        agent_run.write_json(self.run_dir / "state.json", {"phase": "running", "outcome": None, "placed": True,
                                                           "heartbeat": 1000, "supervisor": 7})
        # Its lock held: a live supervisor, whatever its pid or heartbeat say.
        held = agent_run.try_lock(self.run_dir)
        state = agent_run.recover(self.run_dir, self.deps(None))
        self.assertEqual(state["phase"], "running")
        self.assertFalse(agent_run.orphaned(self.run_dir, self.clock[0]))
        agent_run.unlock(held)
        # Its lock free: no supervisor (killed, the server restarted), so it is cleaned and ended.
        self.assertTrue(agent_run.orphaned(self.run_dir, self.clock[0]))
        state = agent_run.recover(self.run_dir, self.deps(None))
        self.assertEqual((state["phase"], state["outcome"], state["cleaned"]), ("done", "failed", True))
        self.assertIn("supervisor stopped", state["detail"])


class Credentials(unittest.TestCase):
    def test_refresh_tokens_never_leave_the_server(self):
        raw = json.dumps({"tokens": {"access_token": ACCESS, "refresh_token": REFRESH, "id_token": "x"},
                          "providers": [{"refreshToken": REFRESH}]}).encode()
        out = agent_run.without_refresh(raw)
        self.assertNotIn(REFRESH.encode(), out)
        self.assertIn(ACCESS.encode(), out)
        self.assertIn(ACCESS, agent_run.secret_values(out))

    def test_a_muse_login_is_copied_without_its_refresh_token(self):
        server = Server(self)
        record = {"provider": "muse", "account": "muse-main",
                  "local_base": str(server.root / "agents" / "aurora" / "homes")}
        data = agent_tool.read_credential(record, server.root)
        self.assertNotIn(REFRESH.encode(), data)
        self.assertEqual(json.loads(data)["providers"]["meta"]["access_token"], ACCESS)
        record = {"provider": "claude", "account": "claude-main", "local_base": record["local_base"]}
        self.assertEqual(agent_tool.read_credential(record, server.root), TOKEN.encode())
        with self.assertRaises(ValueError):
            agent_tool.read_credential({**record, "provider": "grok", "account": "grok-main"}, server.root)

    def test_final_text_per_harness(self):
        self.assertEqual(agent_tool.final_text("claude", json.dumps({"type": "result", "result": "R"})), "R")
        codex = json.dumps({"type": "item.completed", "item": {"type": "agent_message", "text": "C"}})
        self.assertEqual(agent_tool.final_text("codex", codex), "C")
        muse = "\n".join(json.dumps({"payload": {"kind": "run_output_delta", "text": t}}) for t in ("he", "llo"))
        self.assertEqual(agent_tool.final_text("muse", muse), "hello")
        self.assertEqual(agent_tool.final_text("grok", "plain words"), "plain words")
        self.assertIsNone(agent_tool.final_text("muse", json.dumps({"payload": {"kind": "run_started"}})))

    def test_a_claude_token_is_asked_again_while_its_renewal_is_due(self):
        server = Server(self)
        (server.root / "accounts" / "personal").mkdir(parents=True)
        answers = iter([(14, b""), (15, b""), (0, ACCESS.encode() + b"\n")])
        seen, pauses = [], []

        def run(argv, **kwargs):
            seen.append(argv)
            code, out = next(answers)
            return subprocess.CompletedProcess(argv, code, out, b"")

        token = agent_tool.claude_access(server.root, "personal", "p@example.com", helper="/h", claude="/c", run=run,
                                         sleep=pauses.append)
        self.assertEqual(token, ACCESS.encode())
        self.assertEqual(len(seen), 3)
        self.assertEqual(seen[0][:2], ["/h", "access"])
        self.assertEqual(pauses, [agent_tool.ACCESS_PAUSE] * 2)
        with self.assertRaises(ValueError) as caught:
            agent_tool.claude_access(server.root, "personal", "p@example.com", helper="/h", claude="/c",
                                     run=lambda argv, **k: subprocess.CompletedProcess(argv, 12, b"", b""),
                                     sleep=pauses.append)
        self.assertIn("exit 12", str(caught.exception))


class Scripts(unittest.TestCase):
    """The run, place and clean scripts themselves, under /bin/sh, with a stand-in CLI that prints what it was given."""

    def setUp(self):
        self.base = Path(tempfile.mkdtemp()).resolve() / "base"
        self.addCleanup(shutil.rmtree, self.base.parent)
        self.cli = self.base.parent / "fakecli"
        self.cli.write_text('#!/bin/sh\necho "args:$*"\necho "home:$HOME"\necho "token:${CLAUDE_CODE_OAUTH_TOKEN-}"\n'
                            'echo "stdin:$(cat)"\nls "$HOME"\n')
        self.cli.chmod(0o755)

    def sh(self, script, *args, data=b""):
        return subprocess.run(["/bin/sh", "-c", script, "nexus-agent", str(self.base), *args], input=data,
                              capture_output=True, timeout=30, check=False)

    def test_place_run_clean(self):
        placed = self.sh(agent_run.PLACE_SCRIPT, "a-1", "credential", data=TOKEN.encode())
        self.assertIn(b"nexus-agent-placed", placed.stdout)
        self.sh(agent_run.PLACE_SCRIPT, "a-1", "prompt", data=b"the task")
        home = self.base / "a-1"
        self.assertEqual(stat.S_IMODE(self.base.stat().st_mode), 0o700)
        self.assertEqual(stat.S_IMODE(home.stat().st_mode), 0o700)
        self.assertEqual(stat.S_IMODE((home / "credential").stat().st_mode), 0o600)
        ctl = self.base.parent / "ctl"
        ctl.mkdir()
        ran = self.sh(agent_run.RUN_SCRIPT, "a-1", str(self.base.parent), "claude", str(ctl), "--", str(self.cli),
                      "-p", agent_tool.PROMPT_FILE)
        out = ran.stdout.decode()
        self.assertEqual(ran.returncode, 0, ran.stderr)
        self.assertIn(f"args:-p {home}/prompt", out)
        self.assertIn(f"home:{home}", out)
        self.assertIn(f"token:{TOKEN}", out)
        self.assertIn("stdin:the task", out)
        self.assertNotIn("credential", out.split("stdin:")[1], "the token file is gone before the CLI starts")
        self.assertTrue((ctl / "child.pid").read_text().strip().isdigit(), "the pid is in the control directory")
        self.assertFalse((home / "pid").exists(), "and never in the child's home")
        clean = self.sh(agent_run.CLEAN_SCRIPT, "a-1", str(ctl), "-")
        self.assertIn(b"nexus-agent-clean", clean.stdout)
        self.assertFalse(home.exists())

    def test_a_missing_program_or_folder_says_so(self):
        self.sh(agent_run.PLACE_SCRIPT, "a-2", "prompt", data=b"p")
        ran = self.sh(agent_run.RUN_SCRIPT, "a-2", "/no/such/folder", "codex", "-", "--", str(self.cli))
        self.assertEqual(ran.returncode, 125)
        self.assertIn(b"no folder /no/such/folder", ran.stderr)
        ran = self.sh(agent_run.RUN_SCRIPT, "a-2", str(self.base.parent), "codex", "-", "--", "no-such-cli-anywhere")
        self.assertEqual(ran.returncode, 127)
        self.assertIn(b"no-such-cli-anywhere is not installed", ran.stderr)
        self.assertIn(b"nexus-agent-clean", self.sh(agent_run.CLEAN_SCRIPT, "a-2", "-", "-").stdout)


class McpCall(unittest.TestCase):
    def test_the_claude_drivers_way_in_refuses_a_bad_binding(self):
        out = io.StringIO()
        agent_tool.mcp_call(io.BytesIO(json.dumps({"name": "nexus_agent", "ai": "", "home": "/w"}).encode()), out)
        self.assertIn("invalid", json.loads(out.getvalue())["content"][0]["text"])
        out = io.StringIO()
        agent_tool.mcp_call(io.BytesIO(b'{"name": "nexus_ssh"}'), out)
        self.assertIn("Name nexus_agent", out.getvalue())


if __name__ == "__main__":
    unittest.main()
