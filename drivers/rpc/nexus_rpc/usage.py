"""Read Codex subscription windows for an enrolled slot without opening a thread or starting a turn.

Prints five whole numbers: the weekly percentage used, -1 (Codex has no Fable window), the five-hour percentage used,
1 when the account has credits past its included usage, and when a used-up window resets (Unix seconds, 0: none)."""
import argparse
import asyncio
from pathlib import Path
import sys

from .account_runtime import enrolled, home_for, process_env
from .backends import Failure, subscription
from .codex_account import matches_personal, personal_email
from .driver import Rpc


async def windows(binary, account):
    home = home_for("codex", account)
    if not enrolled(home, "codex"):
        raise ValueError("Slot is signed out.")
    proc = await asyncio.create_subprocess_exec(
        binary, "app-server", "--stdio", "-c", 'forced_login_method="chatgpt"',
        "-c", 'cli_auth_credentials_store="file"', cwd=home, env=process_env("codex", home),
        stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL,
        limit=1 << 20)
    try:
        rpc = Rpc(proc)
        await rpc.call("initialize", {"clientInfo": {"name": "nexus", "version": "1"},
                                      "capabilities": {"experimentalApi": True}})
        await rpc.notify("initialized", {})
        auth = (await rpc.call("account/read", {"refreshToken": False})).get("account") or {}
        if auth.get("type") != "chatgpt":
            raise ValueError("Subscription login required.")
        expected = personal_email(account)
        if expected and not matches_personal(expected, auth.get("email"), auth.get("planType")):
            raise ValueError("Wrong account.")
        subscription("codex", auth.get("planType"))
        snapshot = await rpc.call("account/rateLimits/read", {})
        limits = (snapshot.get("rateLimitsByLimitId") or {}).get("codex") or snapshot.get("rateLimits") or {}
        values = {}
        resets = 0
        if limits.get("limitId") in (None, "codex"):
            for key in ("primary", "secondary"):
                row = limits.get(key) or {}
                used = row.get("usedPercent")
                if type(used) is int and 0 <= used <= 100:
                    values[row.get("windowDurationMins")] = used
                    # A window used up says when it resets (RateLimitWindow resetsAt, Unix seconds): the latest of
                    # them is when the credits come back, as the driver reads it (backends.codex_quota).
                    at = row.get("resetsAt")
                    if used >= 100 and type(at) is int and 0 < at <= 2**53 and at > resets:
                        resets = at
        credits = limits.get("credits") or {}
        available = credits.get("hasCredits") is True or credits.get("unlimited") is True
        return values.get(10080, -1), -1, values.get(300, -1), int(available), resets
    finally:
        if proc.returncode is None:
            proc.kill()
        await proc.wait()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", required=True, type=Path)
    parser.add_argument("--account", required=True)
    args = parser.parse_args()
    if not args.binary.is_absolute():
        return 1
    try:
        print(*asyncio.run(asyncio.wait_for(windows(args.binary, args.account), timeout=9)))
        return 0
    except (OSError, ValueError, Failure, KeyError, TypeError, TimeoutError, EOFError):
        return 1


if __name__ == "__main__":
    sys.exit(main())
