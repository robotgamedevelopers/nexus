"""The AI's GitHub repository, reached through the driver: the Python form of drivers/claude/src/git-grant.ts.

The driver listens on two unix sockets, one per Git service, and for each connection starts ssh itself to the one
repository the server profile grants (`--git-remote git@<alias>:<owner>/<repo>.git`), with the person's ssh setup
for that alias. The AI's git reaches the sockets through Git's ext transport and `url.<ext>.insteadOf` for the
repository's own GitHub URLs, so `git push` and `git fetch` in its checkout work as they always do, while the ssh key
stays outside the sandbox and no other repository or host is reachable through the grant."""
import asyncio
import re
import shutil
import tempfile
from pathlib import Path

REMOTE = re.compile(r"git@([a-z0-9][a-z0-9-]*):([A-Za-z0-9_-]+/[A-Za-z0-9_.-]+)\.git")
SERVICES = ("git-upload-pack", "git-receive-pack")


def parse_remote(remote):
    """(alias, "owner/repo") for a granted remote, or ValueError."""
    match = REMOTE.fullmatch(remote or "")
    if not match or ".." in match[2]:
        raise ValueError("Invalid GitHub repository grant.")
    return match[1], match[2]


def ssh_argv(alias, repository, service):
    """The ssh the driver runs for one connection: only GitHub, only this repository, only this service."""
    if service not in SERVICES:
        raise ValueError("Unknown Git service.")
    return ["/usr/bin/ssh", "-T", "-oBatchMode=yes", "-oStrictHostKeyChecking=yes", "-oClearAllForwardings=yes",
            "-oForwardAgent=no", "-oHostname=github.com", "-p", "22", "git@" + alias,
            f"{service} '{repository}.git'"]


def git_env(directory, repository):
    """The environment the AI's commands get: the repository's GitHub URLs taken over by the grant's sockets."""
    base = f"ext::/usr/bin/nc -U {directory}/%S"
    urls = [f"git@github.com:{repository}.git", f"git@github.com:{repository}",
            f"https://github.com/{repository}.git", f"https://github.com/{repository}",
            f"ssh://git@github.com/{repository}.git"]
    pairs = [("protocol.ext.allow", "user")] + [(f"url.{base}.insteadOf", url) for url in urls]
    env = {"GIT_CONFIG_COUNT": str(len(pairs))}
    for i, (key, value) in enumerate(pairs):
        env[f"GIT_CONFIG_KEY_{i}"] = key
        env[f"GIT_CONFIG_VALUE_{i}"] = value
    return env


class GitGrant:
    """Serves the two sockets while open (`async with`); `sockets` and `env` are what the sandbox is given."""

    def __init__(self, remote, *, spawn=None, base="/private/tmp"):
        self.alias, self.repository = parse_remote(remote)
        self._spawn = spawn or self._ssh
        self._base = base
        self._servers = []
        self.directory = None
        self.sockets = ()
        self.env = {}

    async def _ssh(self, argv):
        return await asyncio.create_subprocess_exec(*argv, stdin=asyncio.subprocess.PIPE,
                                                    stdout=asyncio.subprocess.PIPE, start_new_session=True)

    async def _serve(self, service, reader, writer):
        proc = None
        try:
            proc = await self._spawn(ssh_argv(self.alias, self.repository, service))

            async def inbound():
                while chunk := await reader.read(65536):
                    proc.stdin.write(chunk)
                    await proc.stdin.drain()
                proc.stdin.close()

            async def outbound():
                while chunk := await proc.stdout.read(65536):
                    writer.write(chunk)
                    await writer.drain()

            up = asyncio.ensure_future(inbound())
            await outbound()
            up.cancel()
            await asyncio.gather(up, return_exceptions=True)
        except (OSError, ConnectionError, ValueError):
            pass
        finally:
            if proc and proc.returncode is None:
                try:
                    proc.kill()
                except ProcessLookupError:
                    pass
            if proc:
                await proc.wait()
            writer.close()

    async def __aenter__(self):
        self.directory = Path(tempfile.mkdtemp(prefix="nexus-git-", dir=self._base)).resolve()
        sockets = []
        for service in SERVICES:
            path = self.directory / service
            server = await asyncio.start_unix_server(lambda r, w, s=service: self._serve(s, r, w), str(path))
            self._servers.append(server)
            sockets.append(path)
        self.sockets = tuple(sockets)
        self.env = git_env(self.directory, self.repository)
        return self

    async def __aexit__(self, *exc):
        for server in self._servers:
            server.close()
        for server in self._servers:
            await server.wait_closed()
        if self.directory:
            shutil.rmtree(self.directory, ignore_errors=True)
