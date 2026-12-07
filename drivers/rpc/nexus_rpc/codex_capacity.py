"""Account-scoped admission for Codex app servers and their native child threads."""
import asyncio
import contextlib
import fcntl
import os
from pathlib import Path
import tempfile
import time


@contextlib.contextmanager
def gate(directory):
    with (directory / "gate").open("a") as guard:
        fcntl.flock(guard, fcntl.LOCK_EX)
        yield


def live_tickets(directory, prefix):
    """The lock outlives a driver crash while the app server it started still holds the ticket."""
    tickets = []
    for path in sorted(directory.glob(f"{prefix}-*")):
        with path.open("r") as ticket:
            try:
                fcntl.flock(ticket, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                tickets.append((path, int(ticket.read() or "0")))
            else:
                path.unlink()
    return tickets


@contextlib.contextmanager
def registered_root(directory):
    """Count available sessions so the first turn does not reserve the entire account over its peers."""
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    with gate(directory):
        fd, _ = tempfile.mkstemp(prefix="root-", dir=directory)
        fcntl.flock(fd, fcntl.LOCK_EX)
    try:
        yield
    finally:
        os.close(fd)
        with gate(directory):
            live_tickets(directory, "root")


@contextlib.asynccontextmanager
async def reserve(directory, capacity, wanted):
    """Wait in arrival order. A reservation includes the root plus its native per-session child allowance."""
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    with gate(directory):
        created, name = tempfile.mkstemp(prefix=f"ticket-{time.monotonic_ns():020d}-", dir=directory)
        os.close(created)
        path = Path(name)
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW)
        fcntl.flock(fd, fcntl.LOCK_EX)
    try:
        while True:
            with gate(directory):
                tickets = live_tickets(directory, "ticket")
                free = capacity - sum(width for _, width in tickets)
                first = next(p for p, width in tickets if not width)
                # Codex requires room for at least one child. Share the account between roots already asking.
                roots = max(len(tickets), len(live_tickets(directory, "root")))
                width = min(free, wanted, max(2, capacity // roots))
                if first == path and width >= 2:
                    path.write_text(str(width), encoding="ascii")
                    break
            await asyncio.sleep(0.25)
        yield fd, width
    finally:
        # Drop our descriptor only. An orphaned app server keeps admission until its own exit.
        os.close(fd)
        with gate(directory):
            live_tickets(directory, "ticket")
