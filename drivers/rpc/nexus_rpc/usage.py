"""Read subscription quota windows for an enrolled slot without starting a turn.

Codex prints five whole numbers on line 1: weekly used %, -1, 5h used %, beyond (0|1), reset Unix seconds.
Antigravity prints `-1 -1 -1 <beyond 0|1> <reset Unix seconds>` on line 1, plus `bucket <minutes> <used%> <model>` lines."""
import argparse
import asyncio
from pathlib import Path
import sys

from .account_runtime import enrolled, home_for, process_env, walled
from .antigravity_account import (
    QuotaUnauthorized, ValidationRequired, chat_command, fetch_cloud_code_quota, read_oauth_token, use_g1_credits_enabled,
)
from .backends import Failure, subscription
from .codex_account import matches_personal, personal_email
from .driver import Rpc
from .quota_rules import RULES


def codex_reading(snapshot):
    """Codex's `account/rateLimits/read` answer as the five numbers the lookup prints (tests/driver/usage_card_cases.json)."""
    limits = (snapshot.get("rateLimitsByLimitId") or {}).get("codex") or snapshot.get("rateLimits") or {}
    rule = RULES["codex"]
    values = {}
    resets = 0
    if limits.get("limitId") in (None, "codex"):
        for key in rule["windows"]:
            row = limits.get(key) or {}
            used = row.get("usedPercent")
            if type(used) is int and 0 <= used <= 100:
                values[row.get("windowDurationMins")] = used
                at = row.get("resetsAt")
                if used >= 100 and type(at) is int and 0 < at <= 2**53 and at > resets:
                    resets = at
    credits = limits.get("credits") or {}
    available = credits.get("hasCredits") is True or credits.get("unlimited") is True
    return values.get(rule["weekMinutes"], -1), -1, values.get(rule["sessionMinutes"], -1), int(available), resets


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
        return codex_reading(await rpc.call("account/rateLimits/read", {}))
    finally:
        if proc.returncode is None:
            proc.kill()
        await proc.wait()


async def _refresh_antigravity_token(binary: Path, home: Path):
    room = home / "room"
    env = process_env("antigravity", home)
    command = await asyncio.to_thread(chat_command, binary, home, str(room))
    proc = await asyncio.create_subprocess_exec(
        *walled(command, env), cwd=room, env=env,
        stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL,
        limit=1 << 20)
    try:
        rpc = Rpc(proc)
        await rpc.call("initialize", {"protocolVersion": 1, "clientCapabilities": {}})
        await rpc.call("session/new", {"cwd": str(room), "mcpServers": []})
    finally:
        if proc.returncode is None:
            proc.kill()
        await proc.wait()


async def antigravity_windows(binary: Path | None, account: str):
    home = home_for("antigravity", account)
    if not enrolled(home, "antigravity"):
        raise ValueError("Slot is signed out.")
    token, expired = read_oauth_token(home)
    if (not token or expired) and binary is not None:
        await _refresh_antigravity_token(binary, home)
        token, expired = read_oauth_token(home)
    if not token:
        raise ValueError("Antigravity login token unavailable.")
    use_g1 = use_g1_credits_enabled(home)
    try:
        return await asyncio.to_thread(fetch_cloud_code_quota, token, timeout=5.0, use_g1_credits=use_g1)
    except ValidationRequired:
        raise   # a new token is refused the same way until the account is verified
    except QuotaUnauthorized:
        if binary is None:
            raise
        await _refresh_antigravity_token(binary, home)
        token, _ = read_oauth_token(home)
        if not token:
            raise
        return await asyncio.to_thread(fetch_cloud_code_quota, token, timeout=5.0, use_g1_credits=use_g1)


def format_antigravity_usage(info: dict) -> list[str]:
    buckets = info.get("buckets") or []
    beyond = int(bool(info.get("beyond")))
    reset_at = int(info.get("reset_at") or 0)
    short = -1
    lines = []
    for b in buckets:
        model = b.get("model") or ""
        if not model and short < 0:
            short = int(b["used_percent"])
        else:
            lines.append(f"bucket {int(b['minutes'])} {int(b['used_percent'])}" + (f" {model}" if model else ""))
    header = f"-1 -1 {short} {beyond} {reset_at}"
    return [header, *lines]


def _refused(provider, why):
    """Exit 1 with the cause as one line on stderr, which the server's log line for the lookup keeps (redacted:
    server/usage_lookup.h). A lookup never fails silently (AGENTS.md): Antigravity's exited 1 with nothing said
    (2026-12-07 and 12-08), so its log line could not say why."""
    print(f"nexus_rpc.usage {provider}: {why}", file=sys.stderr)
    return 1


def _cause(err):
    """`err` in plain words, each short enough that the log's redaction (a word of 16 or more token characters) keeps
    it: the exception's own text, said with what kind of failure it was."""
    said = " ".join(str(err).split())
    if isinstance(err, ValidationRequired):
        return "Google requires this account to be verified in the browser before it serves it (VALIDATION_REQUIRED)"
    if isinstance(err, QuotaUnauthorized):
        return "the provider refused the login" + (f" ({said})" if said else "")
    if isinstance(err, TimeoutError):
        return "timed out at 9 s"
    if isinstance(err, EOFError):
        return "the harness closed before it answered"
    return said or "failed (" + type(err).__name__ + ")"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--provider", choices=("codex", "antigravity"), default="codex")
    parser.add_argument("--binary", required=False, type=Path)
    parser.add_argument("--account", required=True)
    args = parser.parse_args()
    if args.binary is not None and not args.binary.is_absolute():
        return _refused(args.provider, "--binary is not an absolute path")
    if args.provider == "codex" and args.binary is None:
        return _refused(args.provider, "no --binary for codex")
    try:
        if args.provider == "antigravity":
            info = asyncio.run(asyncio.wait_for(antigravity_windows(args.binary, args.account), timeout=9))
            for line in format_antigravity_usage(info):
                print(line)
            return 0
        print(*asyncio.run(asyncio.wait_for(windows(args.binary, args.account), timeout=9)))
        return 0
    except (OSError, ValueError, Failure, KeyError, TypeError, TimeoutError, EOFError, QuotaUnauthorized) as err:
        return _refused(args.provider, _cause(err))


if __name__ == "__main__":
    sys.exit(main())
