"""Inside Nexus, the nexus MCP tools replace the nova-* commands. This is the one table of which tool replaces which.

Every session the Nexus launcher starts (nexus_policy primary-driver and ai-driver, every harness) gets:
  - the table in its standing instructions (instructions()), and
  - a directory of nova-* stand-ins first on its PATH (stand_ins()). A stand-in answers a steered command with one
    line naming the tool and exits 2; a verb the table does not steer runs the real nova-* command further on the PATH.

To move a nova-* command or verb into Nexus (docs/nova-tools.md, "Adding a nova-* command as a Nexus MCP tool"): ship
the tool, then add its row here in the same PR. Only a command whose tool exists gets a row.
"""
import hashlib
import os
from pathlib import Path
import stat
import tempfile

# (nova-* command, verb or "" for every verb, nexus MCP tool)
STEER = (
    ("nova-bus", "send", "nexus_bus_send"),
    ("nova-bus", "who", "nexus_bus_status"),
    ("nova-bus", "pending", "nexus_bus_status"),
    ("nova-bus", "show", "nexus_bus_status"),
    ("nova-cairn", "", "nexus_cairn"),
    ("nova-roadmap", "", "nexus_roadmap"),
    ("nova-reserve", "", "nexus_reserve"),
    ("nova-secrets", "exec", "nexus_secrets"),
    ("nova-config", "", "nexus_registry"),
    ("nova-sprint", "", "nexus_sprint"),
    ("nova-fleet", "", "nexus_fleet"),
    ("nova-sandbox", "", "nexus_sandbox"),
    ("nova-go-cache-clean", "", "nexus_go_cache_clean"),
    # No wall holds an ssh key, a host key or anything of ~/.ssh (Glenn, 2026-11-30): ssh to the fleet is the broker's,
    # nexus_ssh, which runs ssh in the driver as the calling AI, and git reaches GitHub through the git grant's
    # git-connect. A script's ssh or scp is refused here with that name rather than failing on a key it cannot read.
    ("ssh", "", "nexus_ssh"),
    ("scp", "", "nexus_ssh"),
    ("sftp", "", "nexus_ssh"),
)

# The environment variable that names the stand-in directory to a driver whose harness gets its own PATH (drivers/rpc).
ENV = "NEXUS_NOVA_STAND_INS"


def instructions():
    rows = "\n".join(f"- `{command}{' ' + verb if verb else ''}` -> {tool}" for command, verb, tool in STEER)
    return ("Inside Nexus, use the nexus MCP tools, not the nova-* commands. Each command below has a nexus tool that "
            "does its work; run as a shell command inside Nexus it only names that tool:\n" + rows)


def _script(command, here):
    verbs = {}
    for name, verb, tool in STEER:
        if name == command:
            verbs.setdefault(tool, []).append(verb or "*")
    cases = "".join(f"  {'|'.join(v)}) tool={t} ;;\n" for t, v in verbs.items())
    if not any("*" in v for v in verbs.values()):
        cases += "  *) tool= ;;\n"
    return (f"#!/bin/sh\n# Written by the Nexus launcher from policy/nova_steer.py.\n"
            f"case \"${{1-}}\" in\n{cases}esac\n"
            f"if [ -n \"$tool\" ]; then\n"
            f"  echo \"{command}: inside Nexus use the $tool MCP tool instead of this command\" >&2\n"
            f"  exit 2\nfi\n"
            f"# Not a steered verb: the real {command}, further on the PATH (never this stand-in again).\n"
            f"if [ -n \"${{NEXUS_NOVA_STAND_IN-}}\" ]; then echo \"{command}: no {command} beyond the Nexus stand-in\" >&2; exit 127; fi\n"
            f"NEXUS_NOVA_STAND_IN=1\nexport NEXUS_NOVA_STAND_IN\n"
            f"set -f\nkept=\nIFS=:\nfor d in $PATH; do [ \"$d\" = '{here}' ] || kept=\"${{kept:+$kept:}}$d\"; done\n"
            f"unset IFS\nPATH=$kept\nexport PATH\nexec {command} \"$@\"\n")


def stand_ins(root=None):
    """The stand-in directory, written once per table under the temporary directory, owned by this user."""
    # Its real path: a harness's wall grants real paths, and a stand-in finds itself on the PATH by this spelling.
    root = Path(root or tempfile.gettempdir()).resolve()
    commands = sorted({command for command, _, _ in STEER})
    digest = hashlib.sha256(repr(STEER).encode()).hexdigest()[:16]
    here = root / f"nexus-nova-stand-ins-{os.getuid()}-{digest}"
    try:
        info = os.lstat(here)
    except FileNotFoundError:
        stage = Path(tempfile.mkdtemp(prefix=".nexus-nova-", dir=root))
        try:
            for command in commands:
                path = stage / command
                path.write_text(_script(command, here))
                path.chmod(0o755)
            (stage / "env.sh").write_text(f"PATH='{here}':\"$PATH\"\nexport PATH\n")
            stage.chmod(0o755)
            os.rename(stage, here)
        except OSError:
            for child in stage.iterdir():
                child.unlink()
            stage.rmdir()
            if not here.is_dir():
                raise
        info = os.lstat(here)
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o022:
        raise ValueError(f"{here} is not a private directory of this user")
    return here


def steer_environment(environ, root=None):
    """Put the stand-ins first on environ's PATH, name them for the drivers, and for Claude's shell (which reads the
    person's shell profile, which may put the real commands first again) in a file Claude sources before each command."""
    here = stand_ins(root)
    environ["PATH"] = f"{here}:{environ['PATH']}" if environ.get("PATH") else str(here)
    environ[ENV] = str(here)
    environ.setdefault("CLAUDE_ENV_FILE", str(here / "env.sh"))
    return here
