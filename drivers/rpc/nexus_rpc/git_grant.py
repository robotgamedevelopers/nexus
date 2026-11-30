"""GitHub for an AI through its driver: the AI's own `git pull` and `git push` reach GitHub with no key in its sandbox.

The driver listens on two unix sockets, one per Git service. The AI's git reaches them through Git's ext transport
(`url.<ext>.insteadOf` for GitHub's ssh and https URLs) and the `git-connect` helper beside this file, which sends the
repository's name and then the Git protocol stream. For each connection the driver runs ssh itself, outside the
sandbox, to github.com with the person's ssh setup for `alias` ("github.com": the person's own GitHub login, Glenn
2026-11-29), and writes one line to the server log. The AI reads neither the key nor the token, and its connections
reach only github.com and only Git's two services."""
import asyncio
import re
import shutil
import sys
import tempfile
from pathlib import Path

ALIAS = re.compile(r"[a-z0-9][a-z0-9.-]*")
REPOSITORY = re.compile(r"[A-Za-z0-9][A-Za-z0-9_-]*/[A-Za-z0-9_.-]+")
SERVICES = ("git-upload-pack", "git-receive-pack")
HELPER = Path(__file__).with_name("git-connect")
GITHUB_URLS = ("git@github.com:", "ssh://git@github.com/", "https://github.com/")


def log(ai, tool, target, command, result):
    """One plain line per brokered call; the driver's stderr is the server log."""
    print(f"nexus broker: ai={ai or '-'} tool={tool} target={target} command={command} result={result}",
          file=sys.stderr, flush=True)


def parse_alias(alias):
    if not ALIAS.fullmatch(alias or "") or ".." in alias:
        raise ValueError("Invalid GitHub ssh alias.")
    return alias


def parse_repository(name):
    """"owner/repo" from what the AI's git asked for (owner/repo or owner/repo.git), or ValueError."""
    name = name.removesuffix("/").removesuffix(".git")
    if not REPOSITORY.fullmatch(name) or ".." in name:
        raise ValueError("Invalid GitHub repository.")
    return name


def ssh_argv(alias, repository, service):
    """The ssh the driver runs for one connection: only github.com, only one of Git's two services."""
    if service not in SERVICES:
        raise ValueError("Unknown Git service.")
    return ["/usr/bin/ssh", "-T", "-oBatchMode=yes", "-oStrictHostKeyChecking=yes", "-oClearAllForwardings=yes",
            "-oForwardAgent=no", "-oHostname=github.com", "-p", "22", "git@" + alias,
            f"{service} '{parse_repository(repository)}.git'"]


def git_env(directory):
    """The environment the AI's commands get: every GitHub URL taken over by the grant's sockets, through the copy of
    git-connect in the grant's own directory (which every sandbox here reads)."""
    base = f"ext::/bin/sh {directory}/git-connect {directory} %S "
    pairs = [("protocol.ext.allow", "user")] + [(f"url.{base}.insteadOf", url) for url in GITHUB_URLS]
    env = {"GIT_CONFIG_COUNT": str(len(pairs))}
    for i, (key, value) in enumerate(pairs):
        env[f"GIT_CONFIG_KEY_{i}"] = key
        env[f"GIT_CONFIG_VALUE_{i}"] = value
    return env


# Where the drivers keep their sockets (this grant's, and the project tools' MCP socket): never /tmp or TMPDIR, which every
# sandbox may write (docs/policy.md "The process wall"), so no AI's sandbox can remove another session's socket or reach
# it through a grant. Each sandbox is given its own sockets by name.
SOCKET_ROOT = "/var/tmp"


class GitGrant:
    """Serves the two sockets while open (`async with`); `directory`, `sockets` and `env` are what the sandbox gets."""

    def __init__(self, alias="github.com", *, ai="", spawn=None, base=SOCKET_ROOT):
        self.alias = parse_alias(alias)
        self.ai = ai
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
        repository = "?"
        result = "refused"
        try:
            line = await reader.readuntil(b"\n")
            repository = parse_repository(line.decode(errors="replace").strip()[:512])
            proc = await self._spawn(ssh_argv(self.alias, repository, service))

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
            await proc.wait()
            result = f"exit {proc.returncode}"
        except (OSError, ConnectionError, ValueError, asyncio.IncompleteReadError, asyncio.LimitOverrunError):
            pass
        finally:
            if proc and proc.returncode is None:
                try:
                    proc.kill()
                except ProcessLookupError:
                    pass
                await proc.wait()
            writer.close()
            log(self.ai, "git", f"github.com/{repository}", service, result)

    async def __aenter__(self):
        self.directory = Path(tempfile.mkdtemp(prefix="nexus-git-", dir=self._base)).resolve()
        shutil.copyfile(HELPER, self.directory / "git-connect")
        sockets = []
        for service in SERVICES:
            path = self.directory / service
            server = await asyncio.start_unix_server(lambda r, w, s=service: self._serve(s, r, w), str(path))
            self._servers.append(server)
            sockets.append(path)
        self.sockets = tuple(sockets)
        self.env = git_env(self.directory)
        return self

    async def __aexit__(self, *exc):
        for server in self._servers:
            server.close()
        for server in self._servers:
            await server.wait_closed()
        if self.directory:
            shutil.rmtree(self.directory, ignore_errors=True)
