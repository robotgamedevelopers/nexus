"""GitHub and ssh for an AI as Nexus tools: run by the driver, outside the AI's sandbox, on the person's own logins.

nexus_github runs `gh` with the person's GitHub login (pull requests, issues, checks, the API); nexus_ssh runs a command
on a fleet machine, or copies a file between the AI's home and one, with the person's ssh setup. The AI never reads the
token or a key: gh's commands that would print, change or move a credential or touch this machine's files are refused,
and so is any argument that names a local file. Each call is one plain line in the server log (git_grant.log)."""
import asyncio
import os
import re
import shutil
import signal
import tempfile
from pathlib import Path

from .git_grant import log

GITHUB = "nexus_github"
SSH = "nexus_ssh"
TOOLS = [
    {"name": GITHUB,
     "description": "Run the GitHub CLI (gh) on the person's GitHub login: pull requests, issues, Actions runs and "
                    "checks, repositories, releases, search and the API. Give gh's arguments without 'gh', and name "
                    "the repository with --repo owner/name. Plain git pull and git push in your home already work.",
     "inputSchema": {"type": "object", "required": ["args"], "additionalProperties": False, "properties": {
         "args": {"type": "array", "minItems": 1, "items": {"type": "string"}}}}},
    {"name": SSH,
     "description": "Run a command on a fleet machine by its ssh name (run), or copy a file from your home to one "
                    "(copy_to) or from one into your home (copy_from).",
     "inputSchema": {"type": "object", "required": ["action", "host"], "additionalProperties": False, "properties": {
         "action": {"type": "string", "enum": ["run", "copy_to", "copy_from"]},
         "host": {"type": "string"},
         "command": {"type": "string", "description": "For run: the shell command on the machine"},
         "path": {"type": "string", "description": "For copy_to and copy_from: the file in your home"},
         "remote": {"type": "string", "description": "For copy_to and copy_from: the path on the machine"}}}},
]
NAMES = {tool["name"] for tool in TOOLS}

# gh's top-level commands an AI may run. Left out: auth, config, secret, variable, ssh-key, gpg-key, codespace,
# extension, alias, gist and the rest, which print, change or hold a credential or a setting.
GH_COMMANDS = {"pr", "issue", "run", "workflow", "repo", "api", "release", "search", "label", "status", "cache"}
# Subcommands that write this machine's files outside the AI's home, or check out into the driver's directory.
GH_REFUSED = {("repo", "clone"), ("repo", "fork"), ("release", "download"), ("run", "download"), ("pr", "checkout"),
              ("repo", "sync"), ("repo", "set-default"), ("repo", "deploy-key"), ("release", "upload")}
GH_FILE_FLAGS = {"--input", "--body-file", "-F", "--field", "--notes-file"}
HOST = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]*")
LIMIT = 131072


def text(code, output, truncated=False):
    body = output.decode(errors="replace") + ("\n[output truncated]" if truncated else "")
    return {"content": [{"type": "text", "text": f"Exit {code}\n{body}"}], "isError": code != 0}


def refused(why):
    return {"content": [{"type": "text", "text": why}], "isError": True}


def gh_argv(args, gh=None):
    """gh's argv for an AI's arguments, or ValueError saying why it is refused."""
    if not isinstance(args, list) or not args or not all(isinstance(a, str) and "\0" not in a for a in args):
        raise ValueError("Give gh's arguments as a list of strings.")
    if args[0] not in GH_COMMANDS:
        raise ValueError(f"gh {args[0]} is not offered: the commands are {', '.join(sorted(GH_COMMANDS))}.")
    if len(args) > 1 and (args[0], args[1]) in GH_REFUSED:
        raise ValueError(f"gh {args[0]} {args[1]} would use this machine's files outside your home: refused.")
    for arg in args:
        flag = arg.split("=", 1)[0]
        if flag in GH_FILE_FLAGS or arg.startswith("@") or "=@" in arg or (args[0] == "api" and flag == "--hostname"):
            raise ValueError(f"{arg!r} names a local file or another host: give the content inline instead.")
    return [gh or shutil.which("gh") or "/opt/homebrew/bin/gh", *args]


def home_file(home, path, *, exists):
    """A file in the AI's home, resolved; never in its .git."""
    root = Path(home).resolve(strict=True)
    if not isinstance(path, str) or not path:
        raise ValueError("Name a file in your home.")
    try:
        target = (root / path).resolve(strict=True) if exists else (root / path).parent.resolve(strict=True) / Path(path).name
    except (OSError, RuntimeError):
        raise ValueError("Name a file in your home.") from None
    if not exists and target.is_symlink():
        raise ValueError("The file in your home is a link: name the file itself.")
    if not target.is_relative_to(root) or target == root or ".git" in target.relative_to(root).parts:
        raise ValueError("The file must be in your home, outside its .git.")
    if exists and not target.is_file():
        raise ValueError("Name a file in your home.")
    return target


def ssh_argv(arguments, home):
    """ssh's or scp's argv for an AI's call, or ValueError."""
    action, host = arguments.get("action"), arguments.get("host")
    if not isinstance(host, str) or not HOST.fullmatch(host):
        raise ValueError("Name a fleet machine by its ssh name.")
    options = ["-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes", "-oForwardAgent=no"]
    if action == "run":
        command = arguments.get("command")
        if not isinstance(command, str) or not command.strip():
            raise ValueError("Give the command to run.")
        return ["/usr/bin/ssh", *options, "--", host, command]
    remote = arguments.get("remote")
    if not isinstance(remote, str) or not remote or remote.startswith("-") or "\n" in remote:
        raise ValueError("Give the path on the machine.")
    if action == "copy_to":
        return ["/usr/bin/scp", "-q", *options, "--", str(home_file(home, arguments.get("path"), exists=True)),
                f"{host}:{remote}"]
    if action == "copy_from":
        return ["/usr/bin/scp", "-q", *options, "--", f"{host}:{remote}",
                str(home_file(home, arguments.get("path"), exists=False))]
    raise ValueError("The action is run, copy_to or copy_from.")


async def run(argv, cwd, timeout=600):
    proc = await asyncio.create_subprocess_exec(*argv, cwd=cwd, stdin=asyncio.subprocess.DEVNULL,
                                                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT,
                                                start_new_session=True,
                                                env={**os.environ, "GH_PROMPT_DISABLED": "1", "NO_COLOR": "1"})
    output, truncated = bytearray(), False
    try:
        async with asyncio.timeout(timeout):
            while chunk := await proc.stdout.read(32768):
                room = LIMIT - len(output)
                output.extend(chunk[:room])
                truncated |= len(chunk) > room
            await proc.wait()
    finally:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        await proc.wait()
    return proc.returncode, bytes(output), truncated


async def call(name, arguments, *, ai, home, runner=run):
    """One tool call: the result for the AI, and one line in the server log."""
    arguments = arguments if isinstance(arguments, dict) else {}
    try:
        if name == GITHUB:
            argv = gh_argv(arguments.get("args"))
            target, command = "github.com", " ".join(argv[1:])[:300]
        else:
            if not home:
                raise ValueError("This conversation has no home for ssh copies.")
            argv = ssh_argv(arguments, home)
            target, command = arguments["host"], (arguments.get("command") or arguments.get("action"))[:300]
    except (ValueError, OSError) as error:
        log(ai, name, "-", "-", f"refused: {error}")
        return refused(str(error))
    with tempfile.TemporaryDirectory(prefix="nexus-broker-") as cwd:
        try:
            code, output, truncated = await runner(argv, cwd)
        except (OSError, TimeoutError) as error:
            log(ai, name, target, command, f"failed: {error}")
            return refused(f"The call did not finish: {error}")
    log(ai, name, target, " ".join(command.split()), f"exit {code}")
    return text(code, output, truncated)
