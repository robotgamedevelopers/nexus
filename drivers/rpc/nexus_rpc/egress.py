"""The project shell's only way out to the network (lockdown step 2, docs/secrets.md "Lockdown"): an HTTP proxy the
driver runs on 127.0.0.1, which the wall (nexus-sandbox --net-deny --net-allow) leaves as the shell's one connection.
It reaches only the names in ALLOWED_HOSTS, on https or http, and only where every address a name resolves to is a
public one: no address given as a number, no other port, so no ssh and no machine of the fleet, and not GitHub's API.
Those go through the server's tools. The same list as the Claude driver's (drivers/claude/src/egress.ts kAllowedHosts;
test_egress checks they agree).

The request head is parsed by a pure function (request_head), the decision is pure (outside_allowed, refused_address),
and the connection and the lookup are seams, so the unit tests use no socket and no network.
"""
import asyncio
import ipaddress
import socket

ALLOWED_HOSTS = (
    "registry.npmjs.org", "pypi.org", "files.pythonhosted.org", "proxy.golang.org", "sum.golang.org",
    "dl.google.com", "go.dev", "golang.org", "crates.io", "static.rust-lang.org", "github.com",
    "objects.githubusercontent.com", "release-assets.githubusercontent.com", "raw.githubusercontent.com",
    "cdn.kernel.org", "mirrors.edge.kernel.org", "www.dest-unreach.org",
)
DENIED_HOSTS = ("api.github.com", "uploads.github.com")
ALLOWED_PORTS = (443, 80)
MAX_HEAD = 65536
HANDSHAKE_SECONDS = 10


def outside_allowed(host, port):
    """Why the shell may not reach host:port, or None when it may."""
    name = host.strip("[]").rstrip(".").lower()
    try:
        ipaddress.ip_address(name)
        return (f"{host} is an address, not a name: the shell reaches only the package registries and build downloads "
                "by name; other machines go through the nexus tools")
    except ValueError:
        pass
    if port not in ALLOWED_PORTS:
        return f"port {port} is closed to the shell (https and http only); ssh goes through the nexus tools"
    under = lambda h: name == h or name.endswith("." + h)
    if any(map(under, DENIED_HOSTS)) or not any(map(under, ALLOWED_HOSTS)):
        return (f"{host} is not a package registry or build download the shell may reach; GitHub and the fleet go "
                "through the nexus tools")
    return None


def refused_address(host, addresses):
    """Why a name that resolved to `addresses` is not connected to: any address that is not public (this machine, the
    local network, the tailnet), or none at all."""
    if not addresses:
        return f"{host} does not resolve"
    for a in addresses:
        if not ipaddress.ip_address(a.split("%")[0]).is_global:
            return f"{host} resolves to {a}, which is not a public address"
    return None


def request_head(buf):
    """A proxy request's head: ("need",), ("too-long",), ("refuse", why), ("connect", host, port, rest) or
    ("forward", host, port, request, rest) for a plain http request with an absolute URL."""
    end = buf.find(b"\r\n\r\n")
    if end < 0:
        return ("too-long",) if len(buf) > MAX_HEAD else ("need",)
    lines = buf[:end].decode("latin-1").split("\r\n")
    rest = buf[end + 4:]
    parts = lines[0].split(" ")
    if len(parts) != 3:
        return ("refuse", f"not a proxy request: {lines[0]}")
    method, target, version = parts
    if method == "CONNECT":
        host, sep, port = target.rpartition(":")
        if not sep or not host or not port.isdigit():
            return ("refuse", f"bad CONNECT target {target}")
        return ("connect", host.strip("[]"), int(port), rest)
    if not target.startswith("http://"):
        return ("refuse", f"only http URLs are forwarded, not {target}")
    hostport, _, path = target[len("http://"):].partition("/")
    host, sep, port = hostport.rpartition(":")
    if not sep:
        host, port = hostport, "80"
    if not host or not port.isdigit():
        return ("refuse", f"bad URL {target}")
    headers = [h for h in lines[1:] if not h.lower().startswith(("proxy-", "connection:", "keep-alive:"))]
    request = "\r\n".join([f"{method} /{path} {version}", *headers, "connection: close", "", ""]).encode("latin-1")
    return ("forward", host, int(port), request, rest)


async def _resolve(host, port):
    infos = await asyncio.get_running_loop().getaddrinfo(host, port, type=socket.SOCK_STREAM)
    return [info[4][0] for info in infos]


async def _open(address, port):
    return await asyncio.open_connection(address, port)


class Egress:
    """The proxy: `await start()` listens on a free port of 127.0.0.1 and returns it; `close()` stops it."""

    def __init__(self, resolve=_resolve, connect=_open, handshake=HANDSHAKE_SECONDS):
        self.resolve, self.connect, self.handshake = resolve, connect, handshake
        self.server = None

    async def start(self):
        self.server = await asyncio.start_server(self.serve, "127.0.0.1", 0)
        return self.server.sockets[0].getsockname()[1]

    def close(self):
        if self.server:
            self.server.close()

    async def decide(self, host, port):
        """(address, None) to connect to, or (None, why)."""
        why = outside_allowed(host, port)
        if why:
            return None, why
        try:
            addresses = await self.resolve(host, port)
        except OSError:
            return None, f"{host} does not resolve"
        why = refused_address(host, addresses)
        return (None, why) if why else (addresses[0], None)

    async def serve(self, reader, writer):
        try:
            buf = b""
            async with asyncio.timeout(self.handshake):
                while (head := request_head(buf))[0] == "need":
                    chunk = await reader.read(4096)
                    if not chunk:
                        return
                    buf += chunk
            if head[0] == "too-long":
                return
            if head[0] == "refuse":
                return await self.refuse(writer, head[1])
            host, port = head[1], head[2]
            address, why = await self.decide(host, port)
            if why:
                return await self.refuse(writer, why)
            try:
                up_reader, up_writer = await self.connect(address, port)
            except OSError as e:
                return await self.refuse(writer, f"{host}:{port}: {e}")
            if head[0] == "connect":
                writer.write(b"HTTP/1.1 200 Connection established\r\n\r\n")
                rest = head[3]
            else:
                up_writer.write(head[3])
                rest = head[4]
            if rest:
                up_writer.write(rest)
            await asyncio.gather(self.pipe(reader, up_writer), self.pipe(up_reader, writer))
        except (TimeoutError, OSError, ConnectionError):
            pass
        finally:
            writer.close()

    @staticmethod
    async def refuse(writer, why):
        body = f"nexus: {why}\n".encode()
        writer.write(b"HTTP/1.1 403 Forbidden\r\ncontent-type: text/plain\r\ncontent-length: %d\r\nconnection: close\r\n\r\n"
                     % len(body) + body)
        await writer.drain()

    @staticmethod
    async def pipe(reader, writer):
        try:
            while chunk := await reader.read(65536):
                writer.write(chunk)
                await writer.drain()
        finally:
            try:
                writer.write_eof()
            except (OSError, RuntimeError):
                writer.close()
