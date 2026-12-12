"""The driver's end of a Linux wall's --dial-fd (tools/sandbox/dial.go).

Inside nexus-sandbox on Linux no unix socket is reachable, so a walled harness (Grok, Muse, Antigravity) cannot start
`nc -U <socket>` for the driver's project tools as it does on macOS. The driver gives the wall one end of a socketpair
instead (--dial-fd); the harness's MCP command is `nexus-sandbox dial` (account_runtime.mcp_spec), which sends the
driver one end of a fresh socketpair of its own, a byte at a time with the descriptor attached, and relays its stdin and
stdout over the other. For each descriptor received here the driver opens a connection to its project socket and
relays the two, so project_tools serves it as any other connection (tool_link counts it the same way).
"""

import asyncio
import contextlib
import logging
import os
import socket

LIMIT = 2**20


@contextlib.asynccontextmanager
async def dial_link(path):
    """Yields the descriptor to pass to the harness as --dial-fd; every connection dialled through it reaches the unix
    socket `path` until the context ends."""
    ours, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    ours.setblocking(False)
    loop = asyncio.get_running_loop()
    relays = set()

    def readable():
        while True:
            try:
                data, fds, _, _ = socket.recv_fds(ours, 1, 1)
            except (BlockingIOError, InterruptedError):
                return
            except OSError as exc:
                logging.warning("project tools: the wall's dial socket failed (%s); no harness can dial them", exc)
                loop.remove_reader(ours.fileno())
                return
            if not data and not fds:
                loop.remove_reader(ours.fileno())  # every holder of the wall's end has gone: the host ended
                return
            for fd in fds:
                task = loop.create_task(relay(fd, path))
                relays.add(task)
                task.add_done_callback(relays.discard)

    loop.add_reader(ours.fileno(), readable)
    try:
        yield theirs.fileno()
    finally:
        loop.remove_reader(ours.fileno())
        for task in list(relays):
            task.cancel()
        await asyncio.gather(*relays, return_exceptions=True)
        ours.close()
        theirs.close()


def dialled(fd):
    """Descriptor fd, received from the wall, as a socket when it is a connected unix stream socket; closed and None
    when it is anything else, which is never relayed."""
    try:
        os.set_inheritable(fd, False)
        conn = socket.socket(fileno=fd)
    except OSError as exc:
        os.close(fd)
        logging.warning("project tools: the wall sent a descriptor that is not a socket (%s); refused", exc)
        return None
    if conn.family != socket.AF_UNIX or conn.type != socket.SOCK_STREAM:
        conn.close()
        logging.warning("project tools: the wall sent a socket that is not a unix stream socket; refused")
        return None
    conn.setblocking(False)
    return conn


async def relay(fd, path):
    conn = dialled(fd)
    if conn is None:
        return
    writers = []
    try:
        theirs = await asyncio.open_connection(sock=conn, limit=LIMIT)
        writers.append(theirs[1])
        try:
            served = await asyncio.open_unix_connection(str(path), limit=LIMIT)
        except OSError as exc:
            logging.warning("project tools: a dialled connection could not reach %s (%s)", path, exc)
            return
        writers.append(served[1])
        await asyncio.gather(pipe(theirs[0], served[1]), pipe(served[0], theirs[1]))
    finally:
        for writer in writers:
            writer.close()
        if not writers:
            conn.close()


async def pipe(reader, writer):
    """Everything reader sends, to writer, then the end of it: each side sees the other's end as it comes."""
    try:
        while chunk := await reader.read(65536):
            writer.write(chunk)
            await writer.drain()
        if writer.can_write_eof():
            writer.write_eof()
    except (ConnectionError, OSError) as exc:
        logging.warning("project tools: a dialled connection ended with an error (%s)", exc)
        writer.close()
