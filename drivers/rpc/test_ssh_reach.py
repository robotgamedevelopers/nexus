"""nexus_ssh for a non-admin AI reaches only the machines on broker_tools.NO_SUDO_LOGINS (Glenn, 2026-12-11: "No other
AIs should be able to get root."). One test per form of a machine's name. No real time, no socket, no ssh, no network:
the registry, ssh's settings (ssh -G) and the resolver are all given."""
import asyncio
import ipaddress
import json
import tempfile
import unittest
from unittest import mock

from nexus_rpc import broker_tools
from nexus_rpc.broker_tools import REFUSED, reach_check

TAILNET = "tailbd3740.ts.net"
# As the registry holds them (nova-config machine list): every address the tailnet name, one bare IP.
FLEET = [(name, f"{name}.{TAILNET}") for name in (
    "amd-1", "captain", "git-mas", "git-robot", "hetzner2", "mail", "macbook", "studio", "vision", "web")] + [
    ("win-ns-4", "100.63.183.169")]
IPS = {f"hetzner2.{TAILNET}": "100.65.59.71", f"captain.{TAILNET}": "100.75.25.66", f"vision.{TAILNET}": "100.127.21.49",
       f"git-mas.{TAILNET}": "100.90.0.1", f"amd-1.{TAILNET}": "100.73.175.125"}


def resolve(name):
    """The tailnet's DNS, as a table; an IP literal is itself; anything else resolves to nothing."""
    try:
        return {ipaddress.ip_address(name)}
    except ValueError:
        return {ipaddress.ip_address(IPS[name])} if name in IPS else set()


def ssh_config(table=None):
    """ssh -G as the Studio's ~/.ssh/config answers it: each fleet name in its forms goes to the tailnet name as nova;
    `table` overrides a name (an alias, a different user)."""
    def destination(host):
        if table and host in table:
            return table[host]
        for name, address in FLEET:
            if host in (name, address):
                return address, "nova"
        return host, "glenn"
    return destination


def check(host, destination=None, machines=FLEET):
    return reach_check(host, machines, destination=destination or ssh_config(), resolve=resolve)


class ReachCheck(unittest.TestCase):
    def refused(self, host, words, **kwargs):
        with self.assertRaises(ValueError, msg=host) as caught:
            check(host, **kwargs)
        self.assertTrue(str(caught.exception).startswith(REFUSED), caught.exception)
        self.assertIn(words, str(caught.exception))

    def test_bare_name(self):
        self.assertEqual(check("hetzner2"), "hetzner2")
        self.assertEqual(check("vision"), "vision")
        for host in ("captain", "git-mas", "git-robot", "mail", "web", "studio", "macbook"):
            self.refused(host, "not on the list of machines an AI may reach")

    def test_tailnet_fqdn(self):
        self.assertEqual(check(f"hetzner2.{TAILNET}"), f"hetzner2.{TAILNET}")
        for name in ("captain", "git-mas", "git-robot", "mail", "web"):
            self.refused(f"{name}.{TAILNET}", f"{name} is not on the list")
        # Another tailnet's name for an allowed machine: ssh goes there as-is, and it is none of hetzner2's addresses.
        self.refused("hetzner2.other.ts.net", "not as nova",
                     destination=ssh_config({"hetzner2.other.ts.net": ("hetzner2.other.ts.net", "glenn")}))
        self.refused("hetzner2.other.ts.net", "ssh would connect to hetzner2.other.ts.net",
                     destination=ssh_config({"hetzner2.other.ts.net": ("hetzner2.other.ts.net", "nova")}))

    def test_ip(self):
        # An address the registry holds is the machine's own name for it.
        self.assertEqual(check("100.63.183.169"), "100.63.183.169")
        # A refused machine's tailnet IP is no fleet name; nor is an allowed one's that the registry does not hold.
        self.refused("100.75.25.66", "is not a fleet machine an AI may reach")
        self.refused("100.65.59.71", "is not a fleet machine an AI may reach")
        # A machine whose registry address is an IP, and ssh connects to a refused machine's IP for it.
        self.refused("win-ns-4", "ssh would connect to 100.75.25.66",
                     destination=ssh_config({"win-ns-4": ("100.75.25.66", "nova")}))
        # A refused machine registered by IP is refused by its IP too.
        self.refused("100.90.0.1", "captain is not on the list",
                     machines=[*FLEET[:-1], ("captain", "100.90.0.1")])

    def test_alias(self):
        # An ssh alias to an allowed machine's own address passes (resolved, then compared).
        self.assertEqual(check("hetzner2", destination=ssh_config({"hetzner2": ("100.65.59.71", "nova")})), "hetzner2")
        # An alias that sends an allowed name to a refused machine, by IP or by name, is refused.
        self.refused("hetzner2", "ssh would connect to 100.75.25.66",
                     destination=ssh_config({"hetzner2": ("100.75.25.66", "nova")}))
        self.refused("hetzner2", f"ssh would connect to git-mas.{TAILNET}",
                     destination=ssh_config({"hetzner2": (f"git-mas.{TAILNET}", "nova")}))
        # An alias that does not resolve is refused: nothing to compare.
        self.refused("hetzner2", "ssh would connect to nowhere.example",
                     destination=ssh_config({"hetzner2": ("nowhere.example", "nova")}))
        # The Studio's <name>-glenn aliases are no fleet names.
        for host in ("captain-glenn", "vision-glenn", "hetzner2-root", "b1"):
            self.refused(host, "is not a fleet machine an AI may reach")

    def test_case_differences(self):
        # The checked name, lower case, is what ssh is given: "HETZNER2" would match no Host block in ssh's config.
        self.assertEqual(check("HETZNER2"), "hetzner2")
        self.assertEqual(check(f"Hetzner2.{TAILNET.upper()}"), f"hetzner2.{TAILNET}")
        for host in ("CAPTAIN", "Captain", f"GIT-MAS.{TAILNET.upper()}", "Web"):
            self.refused(host, "is not on the list")

    def test_trailing_dot(self):
        self.assertEqual(check("hetzner2."), "hetzner2")
        self.assertEqual(check(f"hetzner2.{TAILNET}."), f"hetzner2.{TAILNET}")
        for host in ("captain.", f"captain.{TAILNET}.", "MAIL."):
            self.refused(host, "is not on the list")

    def test_user_at_host_forms(self):
        for host in ("nova@hetzner2", "root@hetzner2", "glenn@captain", "nova@captain", f"root@hetzner2.{TAILNET}",
                     "hetzner2:22", "hetzner2 -oProxyCommand=x", "-oProxyCommand=x", "", "@hetzner2"):
            self.refused(host, "name a fleet machine by its name alone")
        self.refused(None, "name a fleet machine by its name alone")
        # ssh's own settings landing as another login than the machine's listed one are refused, root above all.
        for user in ("root", "glenn", ""):
            self.refused("hetzner2", f"ssh would log in to hetzner2 as {user or 'nobody'}",
                         destination=ssh_config({"hetzner2": (f"hetzner2.{TAILNET}", user)}))

    def test_a_new_machine_is_refused_by_default(self):
        self.refused("newbox", "newbox is not on the list", machines=[*FLEET, ("newbox", f"newbox.{TAILNET}")])
        self.refused("newbox", "is not a fleet machine an AI may reach")

    def test_a_name_two_records_share_is_refused_if_either_is_refused(self):
        self.refused("shared", "captain is not on the list",
                     machines=[("hetzner2", "shared"), ("captain", "shared")])

    def test_the_list_is_the_checked_one(self):
        self.assertEqual(set(broker_tools.NO_SUDO_LOGINS), {
            "amd-1", "amd-2", "amd-3", "hetzner1", "hetzner2", "hulk", "intel", "mini-m5", "models", "vision",
            "win-ns-4"})
        self.assertEqual(set(broker_tools.NO_SUDO_LOGINS.values()), {"nova"})
        for refused in ("captain", "git-mas", "git-robot", "mail", "web", "studio", "macbook"):
            self.assertNotIn(refused, broker_tools.NO_SUDO_LOGINS)


def registry(context, arguments):
    items = [{"fields": {"name": name, "address": address}} for name, address in FLEET]
    return {"isError": False, "content": [{"type": "text", "text": json.dumps({"result": {"status": "ok"},
                                                                               "items": items})}]}


class Call(unittest.TestCase):
    """The whole call: a non-admin AI's is checked before anything runs; the admin's is as it was."""

    def run_call(self, host, **kwargs):
        ran = []

        async def runner(argv, cwd, timeout=None, **_):
            ran.append(argv)
            return 0, f"nexus-job-started {JOB}\nnexus-job-exit {JOB} 0 0\n".encode(), False

        with tempfile.TemporaryDirectory() as home, mock.patch("sys.stderr"), \
                mock.patch.object(broker_tools.registry_tool, "call", registry), \
                mock.patch.object(broker_tools, "this_machine", lambda host: False), \
                mock.patch.object(broker_tools, "ssh_destination", ssh_config()), \
                mock.patch.object(broker_tools, "resolve_addresses", resolve):
            result = asyncio.run(broker_tools.call("nexus_ssh", {"action": "run", "host": host, "command": "id"},
                                                   ai="stella", home=home, registry=("/v",), runner=runner,
                                                   job=lambda: JOB, **kwargs))
        return result, ran

    def test_non_admin_reaches_an_allowed_machine_by_its_checked_name(self):
        result, ran = self.run_call("HETZNER2.")
        self.assertFalse(result["isError"], result)
        self.assertEqual(ran[0][-2], "hetzner2")

    def test_non_admin_is_refused_before_ssh_runs(self):
        for host in ("captain", f"captain.{TAILNET}", f"git-robot.{TAILNET}", "mail.", "WEB", "nova@captain"):
            result, ran = self.run_call(host)
            self.assertTrue(result["isError"], host)
            self.assertTrue(result["content"][0]["text"].startswith(REFUSED), result)
            self.assertEqual(ran, [], host)

    def test_admin_is_unchanged(self):
        for host in ("captain", f"captain.{TAILNET}", "Captain"):
            result, ran = self.run_call(host, admin=True)
            self.assertFalse(result["isError"], (host, result))
            self.assertEqual(ran[0][-2], host)
        # A binding that does not say admin exactly is not the admin's.
        result, ran = self.run_call("captain", admin="yes")
        self.assertTrue(result["isError"])
        self.assertEqual(ran, [])

    def test_only_the_admin_binding_is_marked(self):
        from nexus_rpc.driver import broker_binding
        self.assertEqual(broker_binding("codex", False, "stella", "/w", None),
                         {"ai": "stella", "home": "/w", "registry": None})
        self.assertEqual(broker_binding("codex", False, "rowan", "/w", None, admin=True),
                         {"ai": "rowan", "home": "/w", "registry": None, "admin": True})

    def test_the_claude_drivers_call_is_never_the_admins(self):
        # mcp_call (drivers/claude/src/broker.ts, only for a walled AI) takes no admin field from its request.
        import io
        request = {"name": "nexus_ssh", "arguments": {"action": "run", "host": "captain", "command": "id"},
                   "ai": "stella", "home": "", "registry": ["/v"], "admin": True}
        seen = {}

        async def call_tool(name, arguments, **kwargs):
            seen.update(kwargs)
            return {"isError": False, "content": []}

        broker_tools.mcp_call(io.BytesIO(json.dumps(request).encode()), io.StringIO(), call_tool=call_tool)
        self.assertNotIn("admin", seen)


JOB = "0123456789abcdef"

if __name__ == "__main__":
    unittest.main()
