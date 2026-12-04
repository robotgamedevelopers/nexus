"""The upstream of Codex's network proxy for an AI that is not the admin: every port but ssh's (n2-ai-no-ssh).

Codex's profile has no port rules: its own proxy (features.network_proxy) lets a command reach any host on any port
it allows, port 22 included (measured with codex 0.153.4 on mini-m5, 2026-12-04: CONNECT github.com:22 connected), and
macOS will not apply a second Seatbelt profile around Codex's own (sandbox_apply: Operation not permitted). So the
driver runs this proxy on 127.0.0.1 and gives the app server HTTP_PROXY and HTTPS_PROXY naming it, with
`network.allow_upstream_proxy=true` and SOCKS5 off (codex_account.permission_settings): every request a command makes
through Codex's proxy comes here, and one for port 22 gets 403 naming nexus_ssh, the one way to ssh (Codex has already
told the command its tunnel is open, so the command sees the connection close, with nothing from port 22; ssh's own
stand-in names nexus_ssh). A command reaches no other address: Codex's Seatbelt profile lets the sandbox connect only
to its proxy's ports. The app server's own requests (the model's) come through here too, on 443.

The parsing and the decision are plain functions (request, refusal), tested with no socket; Egress is the server."""
import asyncio
import contextlib
import re
import sys

SSH_PORT = 22
REFUSAL = ("port 22 is ssh, which the AI's commands never reach directly: use the nexus_ssh tool, which the nexus "
           "server runs")
# The request line and headers a proxy client sends, at most: past it the client is refused.
HEAD_LIMIT = 64 * 1024
_AUTHORITY = re.compile(r"(?:\[(?P<v6>[0-9A-Fa-f:.]+)\]|(?P<host>[A-Za-z0-9_.-]+)):(?P<port>[0-9]{1,5})")
_ABSOLUTE = re.compile(r"(?P<scheme>https?)://(?P<authority>[^/?#\s]+)(?P<path>[^\s]*)", re.IGNORECASE)


class Refused(ValueError):
    """A request this proxy answers with an error status and does not forward."""

    def __init__(self, status, reason):
        super().__init__(reason)
        self.status = status


def authority(text, default_port=None):
    """(host, port) of host:port, [v6]:port, or a bare host with default_port."""
    match = _AUTHORITY.fullmatch(text)
    if match:
        port = int(match["port"])
        if not 0 < port < 65536:
            raise Refused(400, "the port is out of range")
        return match["v6"] or match["host"], port
    if default_port and re.fullmatch(r"\[[0-9A-Fa-f:.]+\]|[A-Za-z0-9_.-]+", text):
        return text.strip("[]"), default_port
    raise Refused(400, "the request names no host and port")


def request(line):
    """A proxy request line, parsed: (method, host, port, first line to send upstream or None for a tunnel)."""
    parts = line.split(" ")
    if len(parts) != 3 or not parts[2].startswith("HTTP/1."):
        raise Refused(400, "not an HTTP/1 proxy request")
    method, target, version = parts
    if method == "CONNECT":
        host, port = authority(target)
        return method, host, port, None
    match = _ABSOLUTE.fullmatch(target)
    if not match or not re.fullmatch(r"[A-Z]+", method):
        raise Refused(400, "a proxy request names an absolute http URL")
    host, port = authority(match["authority"], 443 if match["scheme"].lower() == "https" else 80)
    return method, host, port, f"{method} {match['path'] or '/'} {version}"


def refusal(port):
    """Why a request for this port is not forwarded, or None: port 22 never is."""
    return REFUSAL if port == SSH_PORT else None


def answer(status, reason):
    """The response for a refused request, its reason in the body for the AI to read."""
    words = {400: "Bad Request", 403: "Forbidden", 502: "Bad Gateway"}[status]
    body = f"nexus: {reason}\n".encode()
    return (f"HTTP/1.1 {status} {words}\r\nContent-Type: text/plain\r\nContent-Length: {len(body)}\r\n"
            f"Connection: close\r\n\r\n").encode() + body


def log(ai, host, port, result):
    """One line per refusal; the driver's stderr is the server log."""
    print(f"nexus egress: ai={ai or '-'} target={host}:{port} result={result}", file=sys.stderr, flush=True)


async def _pipe(reader, writer):
    try:
        while data := await reader.read(65536):
            writer.write(data)
            await writer.drain()
    except (ConnectionError, OSError):
        pass
    finally:
        with contextlib.suppress(Exception):
            writer.close()


class Egress:
    """The proxy, for the life of a host: `async with Egress(ai) as egress`, then egress.env for the app server."""

    def __init__(self, ai=None):
        self.ai = ai
        self.server = None
        self.url = None
        self.refused = []   # (host, port) of each request refused, in order

    @property
    def env(self):
        return {name: self.url for name in ("HTTP_PROXY", "HTTPS_PROXY", "http_proxy", "https_proxy")}

    async def __aenter__(self):
        self.server = await asyncio.start_server(self._serve, "127.0.0.1", 0, limit=HEAD_LIMIT)
        host, port = self.server.sockets[0].getsockname()[:2]
        self.url = f"http://{host}:{port}"
        return self

    async def __aexit__(self, *exc):
        self.server.close()
        with contextlib.suppress(Exception):
            await self.server.wait_closed()

    async def _serve(self, reader, writer):
        try:
            head = await reader.readuntil(b"\r\n\r\n")
            lines = head.decode("latin-1").split("\r\n")
            method, host, port, first = request(lines[0])
            reason = refusal(port)
            if reason:
                log(self.ai, host, port, "refused")
                self.refused.append((host, port))
                raise Refused(403, reason)
            try:
                up_reader, up_writer = await asyncio.open_connection(host, port, limit=65536)
            except OSError as err:
                raise Refused(502, f"{host}:{port} could not be reached ({err.strerror or err})") from err
            if first is None:
                writer.write(b"HTTP/1.1 200 Connection established\r\n\r\n")
            else:
                kept = [h for h in lines[1:] if h and not h.lower().startswith("proxy-")]
                up_writer.write(("\r\n".join([first, *kept]) + "\r\n\r\n").encode("latin-1"))
            await writer.drain()
            await asyncio.gather(_pipe(reader, up_writer), _pipe(up_reader, writer))
        except Refused as err:
            writer.write(answer(err.status, str(err)))
            with contextlib.suppress(Exception):
                await writer.drain()
        except (asyncio.IncompleteReadError, asyncio.LimitOverrunError, ConnectionError, UnicodeError):
            pass
        finally:
            with contextlib.suppress(Exception):
                writer.close()
