"""Install the stand-ins described by launcher/nova_steer.star on each driver's PATH."""
import hashlib
import os
from pathlib import Path
import stat
import tempfile

from launcher import call

# Keep the tuple representation used by installed stand-ins, including across upgrades.
STEER = call("nova_steer", "rows")

# The environment variable that names the stand-in directory to a driver whose harness gets its own PATH (drivers/rpc).
ENV = "NEXUS_NOVA_STAND_INS"


def instructions():
    return call("nova_steer", "instructions")


def _script(command, here):
    return call("nova_steer", "script", command, str(here))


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
