"""Normalize provider discovery responses into the nexus keyboard picker catalog."""

import asyncio
import fcntl
import json
import os
import re
import tempfile
import time
from contextlib import asynccontextmanager
from pathlib import Path

from .account_runtime import ACCOUNT

# Bump when a driver changes how it keeps or names offerings, including ACP effort levels.
# A row from an older driver remains a fallback until discovery succeeds.
CATALOG_FORMAT = {"codex": 1, "muse": 1, "grok": 1, "antigravity": 1}

IDENTIFIER = re.compile(r"[A-Za-z0-9][A-Za-z0-9._:/-]{0,127}")


def private_dirs(path):
    """`path` and each folder above it that is missing, made owner only (0700) whatever the login's umask. Path.mkdir's
    mode applies to the last folder alone: under umask 002 (Ubuntu's default with a group per user) the parents it makes
    are 0775, and the RPC driver refuses an account under a group-writable ~/.nexus or ~/.nexus/server
    (account_runtime.home_for), so every AI on that host would stop."""
    missing = []
    while not path.exists():
        missing.append(path)
        path = path.parent
    for folder in reversed(missing):
        try:
            folder.mkdir(mode=0o700)
        except FileExistsError:
            pass


def model_catalog(rows, resolved=None, default_efforts=None):
    models = {}
    for name, efforts, selected in rows:
        if not isinstance(name, str) or not IDENTIFIER.fullmatch(name):
            continue
        models[name] = list(dict.fromkeys(v for v in efforts if isinstance(v, str) and IDENTIFIER.fullmatch(v))) if isinstance(efforts, list) else []
    if not models:
        return
    catalog = {"order": list(models), "models": models}
    for field, values in (("resolved", resolved), ("default_efforts", default_efforts)):
        if values:
            catalog[field] = {k: v for k, v in values.items() if k in models and isinstance(v, str) and IDENTIFIER.fullmatch(v)}
    return catalog


def catalog_root(directory=None):
    return Path(directory or os.environ.get("NEXUS_CATALOG_DIR") or Path.home() / ".nexus/server/catalogs")


def generation(directory=None):
    try:
        return (catalog_root(directory) / "refresh-generation").read_text().strip()
    except FileNotFoundError:
        return ""
    except (OSError, UnicodeError):
        return None


def write_json(path, data):
    private_dirs(path.parent)
    temp = tempfile.NamedTemporaryFile(mode="w", dir=path.parent, delete=False)
    try:
        with temp:
            temp.write(data)
        os.replace(temp.name, path)
    finally:
        Path(temp.name).unlink(missing_ok=True)


def publish(provider, catalog, directory=None):
    if catalog:
        data = json.dumps(catalog, separators=(",", ":"))
        if len(data) <= 16384:
            write_json(catalog_root(directory) / (provider + ".json"), data)
            return catalog["order"][0]


def save(provider, rows, resolved=None, default_efforts=None, *, directory=None):
    return publish(provider, model_catalog(rows, resolved, default_efforts), directory)


@asynccontextmanager
async def account_lock(path, timeout=15.0):
    private_dirs(path.parent)
    with os.fdopen(os.open(path, os.O_WRONLY | os.O_CREAT, 0o600), "w") as lock:
        deadline = time.monotonic() + timeout
        while True:
            try:
                fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except BlockingIOError:
                if time.monotonic() >= deadline:
                    raise TimeoutError(f"Timed out waiting for catalog lock {path}")
                await asyncio.sleep(0.05)
        yield


def account_path(provider, account, directory=None):
    if not ACCOUNT.fullmatch(account):
        raise ValueError("Invalid catalog account")
    return catalog_root(directory) / "accounts" / account / (provider + ".json")


def read_cache(path):
    try:
        data = json.loads(path.read_text())
        first = data["order"][0]
        if isinstance(first, str) and IDENTIFIER.fullmatch(first) and first in data["models"]:
            return data
    except (OSError, ValueError, KeyError, TypeError, IndexError):
        pass
    return {}


def current_catalog(provider, entry, captured):
    """Match the session's generation, the driver's row format and the 24-hour window."""
    checked = entry.get("checked")
    return (captured is not None and entry.get("generation") == captured
            and entry.get("format") == CATALOG_FORMAT[provider] and type(checked) in (float, int)
            and 0 <= time.time() - checked < 86400)


class CatalogSuperseded(ValueError):
    """A forced refresh must not claim the old fallback as a successful write."""


def same_generation(captured, stamp, *, force):
    if stamp is not None and stamp == captured:
        return True
    if force:
        raise CatalogSuperseded("The catalog generation changed or could not be read. No catalog was written. Retry the refresh.")
    return False


async def session_catalog(provider, account, fetch, *, captured, directory=None, observed=None, observed_at=None, force=False):
    """Share a successful discovery per account/day/generation. Capture before initialize so /update during
    startup still requires a fresh session. ACP already supplies observed models on open."""
    path = account_path(provider, account, directory)
    async with account_lock(path.with_suffix(".lock")):
        stamp = generation(directory)
        previous = read_cache(path)
        first = next(iter(previous.get("order", [])), None)
        if not same_generation(captured, stamp, force=force):
            return first
        # An older ACP open can complete after a newer open observed a changed offering.
        last_open = previous.get("observed_at")
        if (observed_at is not None and isinstance(last_open, (float, int)) and observed_at < last_open <= time.time()
                and previous.get("generation") == stamp):
            if force:
                raise CatalogSuperseded("A newer session already refreshed the catalog. No catalog was written.")
            return first
        if (not force and current_catalog(provider, previous, stamp)
                and (observed is None or all(previous.get(k) == v for k, v in observed.items()))):
            return first
        catalog = observed if observed is not None else await fetch()
        if not same_generation(stamp, generation(directory), force=force) or not catalog:
            return None if force else first
        entry = {**catalog, "checked": time.time(), "generation": stamp, "format": CATALOG_FORMAT[provider]}
        if observed_at is not None:
            entry["observed_at"] = observed_at
        data = json.dumps(entry, separators=(",", ":"))
        if len(data) > 16384 or not publish(provider, {**catalog, "account": account}, directory):
            return None if force else first
        write_json(path, data)
        return catalog["order"][0]


async def listed_catalog(rpc, provider):
    rows = []
    targets = {}
    efforts = {}
    params = {}
    seen = set()
    while True:
        page = await rpc.call("model/list", params)
        if provider == "muse":
            for row in page["models"]:
                efforts[row["modelId"]] = row.get("defaultReasoningEffort")
            rows = [(r["modelId"], r.get("variants"), r.get("isDefault")) for r in page["models"]]
            break
        for row in page["data"]:
            targets[row["id"]] = row.get("model")
            efforts[row["id"]] = row.get("defaultReasoningEffort")
        rows.extend((r["id"], [e["reasoningEffort"] for e in r.get("supportedReasoningEfforts", [])], r.get("isDefault"))
                    for r in page["data"] if not r.get("hidden"))
        cursor = page.get("nextCursor")
        if not cursor:
            break
        if cursor in seen or len(seen) >= 32:
            return
        seen.add(cursor)
        params = {"cursor": cursor}
    return model_catalog(rows, targets, efforts)


def acp_values(options):
    for item in options:
        if "options" in item:
            yield from acp_values(item["options"])
        elif "value" in item:
            yield item["value"]


def acp_option(configs, kind):
    """The model or effort entry of an ACP session's configOptions, or None."""
    names = ("model",) if kind == "model" else ("reasoning_effort", "effort")
    category = "model" if kind == "model" else "thought_level"
    return next((c for c in configs if c.get("category") == category or c.get("id") in names), None)


def acp_models(session, efforts=None, default_efforts=None):
    """Save an ACP session's models. efforts maps a model to the levels it was seen to offer; without it only
    the session's current model has the effort levels the session lists, since ACP lists them for that model alone."""
    configs = session.get("configOptions", [])
    model = acp_option(configs, "model") or {}
    effort = acp_option(configs, "effort") or {}
    legacy = session.get("models") or {}
    offered = list(acp_values(model.get("options", []))) or [r["modelId"] for r in legacy.get("availableModels", [])]
    current = model.get("currentValue") or legacy.get("currentModelId")
    if efforts is None:
        efforts = {current: list(acp_values(effort.get("options", [])))}
    if default_efforts is None and isinstance(current, str):
        cur_effort = effort.get("currentValue")
        if isinstance(cur_effort, str) and cur_effort:
            default_efforts = {current: cur_effort}
    return model_catalog([(value, efforts.get(value, []), value == current) for value in offered],
                         default_efforts=default_efforts)


def acp_catalog(provider, session, efforts=None, *, default_efforts=None, directory=None):
    return publish(provider, acp_models(session, efforts, default_efforts), directory)
