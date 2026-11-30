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
import stat
import sys
import tempfile
from pathlib import Path, PurePosixPath

if sys.platform == "darwin":
    import fcntl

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


def fd_path(fd):
    """Where an open descriptor is, as the kernel has it: a link swapped in after the open cannot move it."""
    if sys.platform == "darwin":
        return os.fsdecode(fcntl.fcntl(fd, fcntl.F_GETPATH, bytes(1024)).split(b"\0", 1)[0])
    return os.readlink(f"/proc/self/fd/{fd}")


def home_root(home):
    """The AI's home as the kernel names it, so it compares with fd_path whatever case or links the setting has."""
    fd = os.open(home, os.O_RDONLY | os.O_DIRECTORY)
    try:
        return Path(fd_path(fd))
    finally:
        os.close(fd)


def in_home(root, real):
    return Path(real).is_relative_to(root) and ".git" not in Path(real).relative_to(root).parts


def copy_out_of_home(home, path, into):
    """A copy, in `into`, of a file in the AI's home (never its .git), checked where it is open: the AI's home is its
    own to change while the copy is made, so nothing is checked by name and then used by name."""
    root = home_root(home)
    if not isinstance(path, str) or not path:
        raise ValueError("Name a file in your home.")
    try:
        fd = os.open(root / path, os.O_RDONLY | os.O_NONBLOCK)
    except OSError:
        raise ValueError("Name a file in your home.") from None
    try:
        info = os.fstat(fd)
        real = Path(fd_path(fd))
        if not stat.S_ISREG(info.st_mode) or real == root:
            raise ValueError("Name a file in your home.")
        if info.st_nlink != 1 or not in_home(root, real):
            raise ValueError("The file must be in your home, outside its .git.")
        folder = Path(tempfile.mkdtemp(dir=into))
        copy = folder / real.name
        with open(fd, "rb", closefd=False) as source, open(copy, "xb") as sink:
            shutil.copyfileobj(source, sink)
        return copy
    finally:
        os.close(fd)


def home_folder(home, path):
    """An open descriptor of the folder in the AI's home that `path` names a file in, and the file's name; checked
    where the folder is open. The name is a plain file name: never empty, `.`, `..` or `.git`."""
    root = home_root(home)
    if not isinstance(path, str) or not path or path.endswith("/"):
        raise ValueError("Name a file in your home.")
    name = PurePosixPath(path).name
    if name in ("", ".", "..", ".git"):
        raise ValueError("Name a file in your home, not a folder.")
    try:
        folder = os.open(root / PurePosixPath(path).parent, os.O_RDONLY | os.O_DIRECTORY)
    except OSError:
        raise ValueError("Name a file in your home.") from None
    if not in_home(root, fd_path(folder)):
        os.close(folder)
        raise ValueError("The file must be in your home, outside its .git.")
    return folder, name


def check_home_target(home, path):
    """Refuse a copy_from before it runs when its file in the home could not be written (write_into_home checks
    again, at the write)."""
    folder, name = home_folder(home, path)
    try:
        if stat.S_ISLNK(os.lstat(name, dir_fd=folder).st_mode):
            raise ValueError("The file in your home is a link: name the file itself.")
    except FileNotFoundError:
        pass
    finally:
        os.close(folder)


def write_into_home(home, path, source):
    """Put `source` at `path` in the AI's home, through the folder's descriptor; never through a link."""
    folder, name = home_folder(home, path)
    try:
        try:
            fd = os.open(name, os.O_WRONLY | os.O_CREAT | os.O_NOFOLLOW | os.O_NONBLOCK, 0o644, dir_fd=folder)
        except OSError:
            raise ValueError("The file in your home is a link or not a file: name the file itself.") from None
        with open(fd, "wb") as sink:
            info = os.fstat(fd)
            if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
                raise ValueError("The file in your home is a link or not a file: name the file itself.")
            os.ftruncate(fd, 0)
            with open(source, "rb") as data:
                shutil.copyfileobj(data, sink)
    finally:
        os.close(folder)


def ssh_argv(arguments, home, cwd):
    """ssh's or scp's argv for an AI's call and what to do once it succeeds (or None), or ValueError. A copy goes
    through `cwd`, the call's own folder, so scp never names a path in the AI's home."""
    action, host = arguments.get("action"), arguments.get("host")
    if not isinstance(host, str) or not HOST.fullmatch(host):
        raise ValueError("Name a fleet machine by its ssh name.")
    options = ["-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes", "-oForwardAgent=no"]
    if action == "run":
        command = arguments.get("command")
        if not isinstance(command, str) or not command.strip():
            raise ValueError("Give the command to run.")
        return ["/usr/bin/ssh", *options, "--", host, command], None
    remote = arguments.get("remote")
    if not isinstance(remote, str) or not remote or remote.startswith("-") or "\n" in remote:
        raise ValueError("Give the path on the machine.")
    if action == "copy_to":
        return ["/usr/bin/scp", "-q", *options, "--", str(copy_out_of_home(home, arguments.get("path"), cwd)),
                f"{host}:{remote}"], None
    if action == "copy_from":
        path = arguments.get("path")
        check_home_target(home, path)
        incoming = Path(cwd) / "incoming"
        return (["/usr/bin/scp", "-q", *options, "--", f"{host}:{remote}", str(incoming)],
                lambda: write_into_home(home, path, incoming))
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
    with tempfile.TemporaryDirectory(prefix="nexus-broker-") as cwd:
        try:
            finish = None
            if name == GITHUB:
                argv = gh_argv(arguments.get("args"))
                target, command = "github.com", " ".join(argv[1:])[:300]
            else:
                if not home:
                    raise ValueError("This conversation has no home for ssh copies.")
                argv, finish = ssh_argv(arguments, home, cwd)
                target, command = arguments["host"], (arguments.get("command") or arguments.get("action"))[:300]
        except (ValueError, OSError) as error:
            log(ai, name, "-", "-", f"refused: {error}")
            return refused(str(error))
        try:
            code, output, truncated = await runner(argv, cwd)
            if code == 0 and finish:
                finish()
        except ValueError as error:
            log(ai, name, target, command, f"refused: {error}")
            return refused(str(error))
        except (OSError, TimeoutError) as error:
            log(ai, name, target, command, f"failed: {error}")
            return refused(f"The call did not finish: {error}")
    log(ai, name, target, " ".join(command.split()), f"exit {code}")
    return text(code, output, truncated)
