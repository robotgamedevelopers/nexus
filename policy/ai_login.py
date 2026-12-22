"""Per-AI post-quantum fleet logins for nexus_ssh.

A non-admin AI's ssh runs outside the sandbox as
`ssh -F /dev/null -i <home>/.ssh/nexus-ai-login/<ai>-pq -l <ai>`.
IdentitiesOnly does not drop IdentityFile lines from the person's ssh config, so the
config file is not read at all. HostName, port and the fleet known_hosts file are set
on the command line. This module names the hosts that have no such login. It does not
open a key.
"""
import re
from pathlib import Path

# A login name: lower case, no path separator. The broker puts it in a key path.
AI_LOGIN_NAME = re.compile(r"[a-z][a-z0-9-]{0,62}")

# nova-fleet ai-logins' default (crash, uptime) plus the managed hosts that have
# no non-admin AI shell (Emma, 2026-12-17). crash is the crash-report store, service-only.
# hetzner-1 (ex-virtualgo) left this list on 2026-12-20: Virtual Go moved to web and
# GameLift, and the box became a CI runner and AI worker machine like amd-1/2/3.
# Deploy logins (action login) are separate.
AI_LOGINS_NEVER = frozenset({
    "crash", "uptime", "git-mas", "git-robot", "web", "mail",
})

# WSL: a login there is root-equivalent, so only the admin (sudo) AI has one.
AI_LOGINS_SUDO_ONLY = frozenset({"captain", "captain-ci"})


def require_ai_login_name(ai):
    """`ai` as a login name, or ValueError. Never a path."""
    if not isinstance(ai, str) or AI_LOGIN_NAME.fullmatch(ai) is None:
        raise ValueError("The AI name is not a login name.")
    return ai


def pq_key_path(ai, home):
    """The path of `ai`'s post-quantum key under `home`. A string: the file is not opened."""
    ai = require_ai_login_name(ai)
    return str(Path(home) / ".ssh" / "nexus-ai-login" / f"{ai}-pq")


def fleet_known_hosts(home):
    """The fleet host-key file ssh-names keeps under `home`. A string: the file is not opened."""
    return str(Path(home) / ".ssh" / "nova-fleet.known_hosts")


def ai_shell_login_refusal(name, os_name=""):
    """Why a non-admin AI has no shell login on the fleet machine `name`, or None.

    A Darwin host is refused too: its post-quantum login is not provisioned yet, and the
    person's key is not a fallback."""
    if name.lower().rstrip(".") in AI_LOGINS_NEVER:
        return f"{name} has no AI shell login."
    if name.lower().rstrip(".") in AI_LOGINS_SUDO_ONLY:
        return f"{name} takes only the admin AI's login."
    if str(os_name).lower() == "darwin":
        return f"{name} is not on a post-quantum login yet."
    return None
