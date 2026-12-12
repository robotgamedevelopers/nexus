"""Refresh a local harness catalog without opening a conversation or submitting input."""

import argparse
import asyncio
import json
import importlib
import logging
import subprocess
import os
import tempfile
import time
from pathlib import Path

from .account_runtime import enrolled, home_for, process_env, walled
from .catalog import (CatalogSuperseded, acp_models, catalog_root, generation, listed_catalog, publish, save,
                      same_generation, session_catalog)
from .driver import Rpc


async def account_catalog(provider, binary, home, *, directory=None):
    captured = generation(directory)
    module = importlib.import_module(f".{provider}_account", __package__)
    room = home / "room"
    command = await asyncio.to_thread(module.chat_command, binary, home, str(room))
    env = process_env(provider, home)
    if provider == "grok":
        env["GROK_AGENT"] = "nexus-conversation"
    proc = await asyncio.create_subprocess_exec(*walled(command, env), cwd=room, env=env,
        stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL,
        limit=2**20)
    try:
        async with asyncio.timeout(10):
            rpc = Rpc(proc)
            if provider in ("grok", "antigravity"):
                init = await rpc.call("initialize", {"protocolVersion": 1, "clientCapabilities": {}})
                if provider == "grok" and any(a.get("id") == "cached_token" for a in init.get("authMethods", [])):
                    await rpc.call("authenticate", {"methodId":"cached_token", "_meta":{"headless":True}})
                observed_at = time.time()
                result = await rpc.call("session/new", {"cwd":str(room), "mcpServers":[]})
                efforts = None
                if provider == "antigravity":
                    from .backends import account_efforts
                    efforts, _ = await account_efforts(rpc, result["sessionId"], result.get("configOptions", []), home, force=True, captured=captured, directory=directory)
                models = acp_models(result, efforts, getattr(rpc, "_acp_default_efforts", None))
                if models:
                    return await session_catalog(provider, home.name, None, directory=directory,
                                                 captured=captured, observed=models, observed_at=observed_at, force=True)
                return None
            else:
                await rpc.call("initialize", {"clientInfo":{"name":"nexus","version":"1"}, "capabilities":{"experimentalApi":True}})
                await rpc.notify("initialized", {})
                return await session_catalog(provider, home.name, lambda: listed_catalog(rpc, provider),
                                             captured=captured, directory=directory, force=True)
    finally:
        if proc.returncode is None:
            proc.kill()
        await proc.wait()


def after_login(provider, binary, home):
    if provider == "codex":
        # Codex's workspace-scoped launch requires the actual AI workspace.
        return
    from .backends import Failure
    try:
        asyncio.run(account_catalog(provider, binary, home))
    except (Failure, OSError, TimeoutError, ValueError, TypeError, KeyError, subprocess.SubprocessError):
        logging.warning("%s discovery unavailable after sign-in; the next turn retries", provider)


async def refresh(provider, binary, *, directory=None):
    captured = generation(directory)
    with tempfile.TemporaryDirectory(prefix="nexus-discovery-") as home:
        env = {"HOME": home, "PATH": os.defpath, "LANG": "en_US.UTF-8", "CODEX_HOME": home,
               "CLAUDE_CONFIG_DIR": home, "XDG_CONFIG_HOME": home}
        commands = {
            "claude": ["--print", "--verbose", "--input-format", "stream-json", "--output-format", "stream-json"],
            "codex": ["app-server"],
            "muse": ["serve", "--provider", "meta"],
        }
        proc = await asyncio.create_subprocess_exec(binary, *commands[provider], cwd=home, env=env,
            stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL,
            limit=2**20)
        try:
            async with asyncio.timeout(25):
                if provider == "claude":
                    req = {"type": "control_request", "request_id": "catalog", "request": {"subtype": "initialize"}}
                    proc.stdin.write(json.dumps(req).encode() + b"\n")
                    await proc.stdin.drain()
                    while line := await proc.stdout.readline():
                        response = json.loads(line).get("response", {})
                        if response.get("request_id") == "catalog":
                            rows = response.get("response", {}).get("models", [])
                            if not rows:
                                raise ValueError("Claude did not advertise its models")
                            same_generation(captured, generation(directory), force=True)
                            return save(provider, [(r["value"], r.get("supportedEffortLevels"), r["value"] == "default") for r in rows], directory=directory)
                    raise ValueError("Claude closed the discovery stream")
                rpc = Rpc(proc)
                await rpc.call("initialize", {"clientInfo": {"name": "nexus", "version": "1"},
                                              "capabilities": {"experimentalApi": True}})
                await rpc.notify("initialized", {})
                models = await listed_catalog(rpc, provider)
                same_generation(captured, generation(directory), force=True)
                return publish(provider, models, directory)
        finally:
            if proc.returncode is None:
                proc.kill()
            await proc.wait()


# Grok and Antigravity list their models only to a signed-in session, so their catalog is read through an account's
# own session, as after_login reads it; the others list theirs to a harness with no login.
SIGNED_IN = ("grok", "antigravity")


def _read_bytes_or_none(path):
    try:
        return path.read_bytes()
    except FileNotFoundError:
        return None


def main(argv=None):
    try:
        return run(argv)
    except CatalogSuperseded as exc:
        raise SystemExit(str(exc)) from None


def run(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("provider", choices=("codex", "claude", "muse", *SIGNED_IN))
    parser.add_argument("binary", type=Path)
    parser.add_argument("--account", help="the signed-in account whose session lists the models "
                        "(grok and antigravity need one; the others take none)")
    parser.add_argument("--catalog-dir", type=Path, default=catalog_root(),
                        help="directory used by the running server's model picker")
    args = parser.parse_args(argv)
    catalog = args.catalog_dir / (args.provider + ".json")
    before = _read_bytes_or_none(catalog)
    binary = args.binary.resolve(strict=True)
    if args.provider not in SIGNED_IN:
        if args.account:
            parser.error(f"{args.provider} lists its models with no login: leave out --account")
        if not asyncio.run(refresh(args.provider, binary, directory=args.catalog_dir)):
            raise SystemExit(f"{args.provider} listed no models, so its catalog was not written")
    else:
        if not args.account:
            parser.error(f"{args.provider} lists its models only to a signed-in session: name its account with --account")
        try:
            home = home_for(args.provider, args.account)
            signed_in = enrolled(home, args.provider)
        except FileNotFoundError:
            signed_in = None
        except ValueError as exc:
            parser.error(f"the {args.provider} account {args.account}: {exc}")
        if not signed_in:
            parser.error(f"the {args.provider} account {args.account} is not signed in: sign it in from the Nexus window")
        if asyncio.run(account_catalog(args.provider, binary, home, directory=args.catalog_dir)) is None:
            raise SystemExit(f"{args.provider} listed no models, so its catalog was not written")
    after = _read_bytes_or_none(catalog)
    if after is None:
        raise SystemExit(f"{args.provider} catalog was not written")
    print("Model list is current." if after == before else "Model list updated.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
