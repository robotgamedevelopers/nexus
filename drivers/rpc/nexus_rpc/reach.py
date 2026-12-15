"""Whether a harness's "authentication required" is a lost login, or a network that is not there.

A harness asks its provider to check or refresh its login before a turn. With no network (a machine just booted, DNS
not up yet, a link down) that check fails too, and some harnesses then answer "authentication required" although the
login is fine: Antigravity's own log says so ("token validation failed due to network error (token may still be
valid)"; the Studio, 2026-12-03, at boot, lookup oauth2.googleapis.com: no such host). Read as a lost login, nexus took
the account's enrollment receipt away and showed the account signed out.

So before a refusal of the login is believed (driver.py, a turn's Failure, and check_session), cut() looks for a
network cause, in this order: the refusal's own words, what the harness wrote to stderr or its own log during this
start, and then a reachability probe of the provider's sign-in host. Any one is enough: the failure is a transient
"can't reach <provider>", the login and its receipt are kept, and the server retries it (Supervisor recoveries, the
health check's recheck). With none, the refusal stands as a lost login, as before.

Every harness the RPC driver runs has a row in PROVIDERS. Time is an argument and the probe is injected: the unit tests
(test_reach.py) use no network.
"""

import asyncio
import os
import re
import socket
import stat
from collections import deque
from pathlib import Path

# The provider each harness signs in with, as the person knows it, and the host its login is checked or refreshed at.
PROVIDERS = {
    "antigravity": ("Google", "oauth2.googleapis.com"),
    "codex": ("OpenAI", "auth.openai.com"),
    "grok": ("xAI", "auth.x.ai"),
    "muse": ("Meta", "api.meta.ai"),
}

# A harness's own log directory under its account home, where it writes what stderr does not carry (Antigravity's glog
# files). Only files written since the start are read.
LOGS = {
    "antigravity": ".gemini/antigravity-cli/log",
}

# What a failed network says, in the words of Go, Node, Rust, Python and the C library, and Antigravity's own line.
_SIGNS = (
    (re.compile(r"token may still be valid", re.I), "the harness says its token may still be valid"),
    (re.compile(r"no such host|name or service not known|nodename nor servname|temporary failure in name resolution|"
                r"getaddrinfo|ENOTFOUND|EAI_AGAIN|dns error|failed to lookup address|could not resolve host", re.I),
     "no DNS answer"),
    (re.compile(r"connection refused|ECONNREFUSED", re.I), "connection refused"),
    (re.compile(r"network is unreachable|no route to host|ENETUNREACH|EHOSTUNREACH|network error|"
                r"network is down|ENETDOWN", re.I), "the network is unreachable"),
    (re.compile(r"i/o timeout|ETIMEDOUT|connection timed out|connect timeout", re.I), "the connection timed out"),
)

TAIL_LINES = 64     # stderr lines kept per harness process
LOG_BYTES = 16384   # the end of each log file read


def sign(text):
    """The network cause `text` names, in a few words, or None."""
    if not text:
        return None
    for pattern, words in _SIGNS:
        if pattern.search(text):
            return words
    return None


class Tail:
    """The last TAIL_LINES lines a harness writes to stderr, drained so that it never blocks on a full pipe. The pipe is
    the tail's own (open()), not the subprocess's: the harness's reaping (driver.reap, communicate) never reads it."""

    def __init__(self, stream=None):
        self.lines = deque(maxlen=TAIL_LINES)
        self.transport = None
        self.task = asyncio.ensure_future(self._drain(stream)) if stream is not None else None

    @classmethod
    async def open(cls):
        """(tail, fd): the write end `fd` goes to the harness as its stderr, and the caller closes its own copy once
        the harness has started."""
        read, write = os.pipe()
        stream = None
        try:
            reader = asyncio.StreamReader(limit=65536)
            stream = os.fdopen(read, "rb", 0)
            transport, _ = await asyncio.get_running_loop().connect_read_pipe(
                lambda: asyncio.StreamReaderProtocol(reader), stream)
        except BaseException:
            if stream is not None:
                stream.close()
            else:
                os.close(read)
            os.close(write)
            raise
        tail = cls(reader)
        tail.transport = transport
        return tail, write

    async def _drain(self, stream):
        try:
            while line := await stream.readline():
                self.lines.append(line.decode("utf-8", "replace").rstrip("\n"))
        except (ValueError, OSError):
            pass    # a line past the stream's limit, or the pipe gone: what was read stays

    def close(self):
        """The harness is reaped: a process it left holding the pipe keeps nothing of the driver's open."""
        if self.task is not None:
            self.task.cancel()
        if self.transport is not None:
            self.transport.close()

    async def settled(self):
        """A moment for the drain to take what the harness wrote to stderr before the line that failed (on a failure
        only: never on a turn that goes well)."""
        if self.task is not None and not self.task.done():
            await asyncio.wait([self.task], timeout=0.05)

    def text(self):
        return "\n".join(self.lines)


def log_text(harness, home, since):
    """The end of each of the harness's own log files written at or after `since` (Unix seconds)."""
    folder = LOGS.get(harness)
    if not folder or home is None:
        return ""
    parts = []
    try:
        for f in sorted(Path(home, folder).iterdir()):
            try:
                fd = os.open(f, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
            except OSError:
                continue
            try:
                with os.fdopen(fd, "rb") as fh:
                    st = os.fstat(fh.fileno())
                    if not stat.S_ISREG(st.st_mode) or st.st_mtime < since:
                        continue
                    fh.seek(max(0, st.st_size - LOG_BYTES))
                    parts.append(fh.read().decode("utf-8", "replace"))
            except OSError:
                continue
    except OSError:
        return ""
    return "\n".join(parts)


async def probe(host, port=443, timeout=3.0):
    """None when a TCP connection to `host` opens within `timeout` seconds; else the network cause, in a few words."""
    try:
        _, writer = await asyncio.wait_for(asyncio.open_connection(host, port), timeout)
    except socket.gaierror:
        return "no DNS answer"
    except ConnectionRefusedError:
        return "connection refused"
    except (TimeoutError, asyncio.TimeoutError):
        return "the connection timed out"
    except OSError:
        return "the network is unreachable"
    writer.close()
    try:
        await writer.wait_closed()
    except OSError:
        pass
    return None


async def cut(harness, *, said="", stderr="", home=None, since=0.0, connect=None):
    """(provider, why) when a refused login came with a network cause, else None. `said`: the refusal's words;
    `stderr`: what the harness wrote there; its own log under `home` since `since`; then `connect(host)`, probe() if
    none is given (looked up at the call, so a test replaces it)."""
    provider, host = PROVIDERS.get(harness, (None, None))
    if provider is None:
        return None
    for text in (said, stderr, log_text(harness, home, since)):
        if (why := sign(text)) is not None:
            return provider, f"{host}: {why}"
    if (why := await (connect or probe)(host)) is not None:
        return provider, f"{host}: {why}"
    return None


async def refusal_cut(harness, exc, rpc, home):
    """(provider, why) when `exc`, a Failure, is a harness's "authentication required" (Rpc.call: no-credential, and
    `ambiguous`, the kind a failed network also gives) and it came with a network cause; else None. A provider's own
    answer that the account has no subscription or is signed out is believed as it is. `rpc`: the harness's Rpc, with
    its stderr tail and start time when it has them."""
    if getattr(exc, "code", None) != "no-credential" or not getattr(exc, "ambiguous", False):
        return None
    said = str(exc) + "\n" + getattr(exc, "detail", "")
    tail = getattr(rpc, "tail", None)
    if tail is not None and sign(said) is None:
        await tail.settled()
    return await cut(harness, said=said, stderr=tail.text() if tail else "", home=home,
                     since=getattr(rpc, "started", 0.0))


def unreachable_text(provider, why):
    return (f"Can't reach {provider} ({why}), so the login could not be checked. It is kept, and nexus tries again "
            f"once {provider} answers.")
