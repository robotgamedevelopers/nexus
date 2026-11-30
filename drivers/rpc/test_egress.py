"""Lockdown step 2 for the project shell (nexus_rpc/egress.py): what it reaches, the request heads, and the proxy
driven with streams and a made-up resolver: no socket, no network, no clock."""
import asyncio
import re
import unittest
from pathlib import Path

from nexus_rpc.egress import ALLOWED_HOSTS, DENIED_HOSTS, Egress, outside_allowed, refused_address, request_head
from nexus_rpc.project_tools import shell_command


class Policy(unittest.TestCase):
    def test_only_the_allowed_names_on_https_or_http(self):
        for host, port in (("registry.npmjs.org", 443), ("files.pythonhosted.org", 443), ("proxy.golang.org", 443),
                           ("index.crates.io", 443), ("codeload.github.com", 443), ("github.com", 443),
                           ("cdn.kernel.org", 80), ("REGISTRY.npmjs.org.", 443)):
            self.assertIsNone(outside_allowed(host, port), (host, port))
        for host, port in (("github.com", 22), ("api.github.com", 443), ("uploads.github.com", 443), ("studio", 22),
                           ("studio.tail1234.ts.net", 443), ("100.64.0.11", 443), ("fd7a:115c:a1e0::1", 443),
                           ("10.0.0.9", 443), ("example.com", 443), ("evilgithub.com", 443),
                           ("registry.npmjs.org", 8080)):
            self.assertIsNotNone(outside_allowed(host, port), (host, port))

    def test_a_name_that_resolves_to_a_private_address_is_refused(self):
        self.assertIsNone(refused_address("github.com", ["140.82.112.3"]))
        for addresses in (["127.0.0.1"], ["140.82.112.3", "10.0.0.9"], ["100.64.0.11"], ["::1"], ["fe80::1%en0"], []):
            self.assertIsNotNone(refused_address("github.com", addresses), addresses)

    def test_same_list_as_the_claude_driver(self):
        source = (Path(__file__).parent.parent / "claude/src/egress.ts").read_text()
        def listed(name):
            block = re.search(name + r" = \[(.*?)\] as const", source, re.S).group(1)
            return tuple(re.findall(r"'([^']+)'", block))
        self.assertEqual(listed("kAllowedHosts"), ALLOWED_HOSTS)
        self.assertEqual(listed("kDeniedHosts"), DENIED_HOSTS)


class Heads(unittest.TestCase):
    def test_connect_forward_and_refusals(self):
        self.assertEqual(request_head(b"CONNECT pypi.org:443 HTTP/1.1\r\nhost: x\r\n\r\nTLS"),
                         ("connect", "pypi.org", 443, b"TLS"))
        self.assertEqual(request_head(b"CONNECT [::1]:22 HTTP/1.1\r\n\r\n")[:3], ("connect", "::1", 22))
        kind, host, port, request, rest = request_head(
            b"GET http://cdn.kernel.org/pub/x?y HTTP/1.1\r\nHost: cdn.kernel.org\r\nProxy-Authorization: z\r\n\r\n")
        self.assertEqual((kind, host, port, rest), ("forward", "cdn.kernel.org", 80, b""))
        self.assertTrue(request.startswith(b"GET /pub/x?y HTTP/1.1\r\n") and b"Proxy-" not in request)
        self.assertEqual(request_head(b"CONNECT pypi.org:4"), ("need",))
        self.assertEqual(request_head(b"x" * 70000), ("too-long",))
        self.assertEqual(request_head(b"CONNECT nohost HTTP/1.1\r\n\r\n")[0], "refuse")
        self.assertEqual(request_head(b"GET https://pypi.org/ HTTP/1.1\r\n\r\n")[0], "refuse")


class Writer:
    def __init__(self):
        self.data, self.closed = b"", False

    def write(self, b):
        self.data += b

    async def drain(self):
        pass

    def write_eof(self):
        pass

    def close(self):
        self.closed = True


class Proxy(unittest.IsolatedAsyncioTestCase):
    async def run_proxy(self, head, addresses):
        looked, opened = [], []

        async def resolve(host, port):
            looked.append(host)
            return addresses

        async def connect(address, port):
            opened.append((address, port))
            up = asyncio.StreamReader()
            up.feed_data(b"upstream")
            up.feed_eof()
            return up, Writer()

        reader = asyncio.StreamReader()
        reader.feed_data(head)
        reader.feed_eof()
        writer = Writer()
        await Egress(resolve, connect).serve(reader, writer)
        return writer, looked, opened

    async def test_refused_before_any_lookup_or_connection(self):
        writer, looked, opened = await self.run_proxy(b"CONNECT studio:22 HTTP/1.1\r\n\r\n", ["10.0.0.9"])
        self.assertTrue(writer.data.startswith(b"HTTP/1.1 403 Forbidden") and b"port 22 is closed" in writer.data)
        self.assertEqual((looked, opened), ([], []))
        self.assertTrue(writer.closed)

    async def test_an_allowed_name_on_a_private_address_is_refused(self):
        writer, looked, opened = await self.run_proxy(b"CONNECT pypi.org:443 HTTP/1.1\r\n\r\n", ["127.0.0.1"])
        self.assertIn(b"not a public address", writer.data)
        self.assertEqual((looked, opened), (["pypi.org"], []))

    async def test_an_allowed_name_connects_to_the_address_checked(self):
        writer, _, opened = await self.run_proxy(b"CONNECT pypi.org:443 HTTP/1.1\r\n\r\n", ["151.101.0.223"])
        self.assertEqual(opened, [("151.101.0.223", 443)])
        self.assertEqual(writer.data, b"HTTP/1.1 200 Connection established\r\n\r\nupstream")


class Shell(unittest.TestCase):
    def test_the_wall_closes_the_network_but_the_proxy(self):
        argv, env = shell_command("/wall", "/root", "/scratch", "pwd",
                                  {"path": "/usr/bin", "reads": [], "env": {}, "egress": 4321})
        i = argv.index("--net-deny")
        self.assertEqual(argv[i + 1:i + 3], ["--net-allow", "127.0.0.1:4321"])
        self.assertEqual(env["HTTPS_PROXY"], "http://127.0.0.1:4321")
        self.assertIn("HTTPS_PROXY", [argv[k + 1] for k, a in enumerate(argv) if a == "--env"])
        self.assertLess(argv.index("--net-deny"), argv.index("--"))


if __name__ == "__main__":
    unittest.main()
