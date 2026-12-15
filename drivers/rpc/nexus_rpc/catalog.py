"""Normalize provider discovery responses into the nexus keyboard picker catalog."""

import json
import os
import re
import tempfile
from pathlib import Path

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


def save(provider, rows, resolved=None, default_efforts=None):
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
    data = json.dumps(catalog, separators=(",", ":"))
    if len(data) > 16384:
        return
    root = Path.home() / ".nexus/server/catalogs"
    private_dirs(root)
    with tempfile.NamedTemporaryFile(mode="w", dir=root, delete=False) as temp:
        temp.write(data)
    os.replace(temp.name, root / (provider + ".json"))
    return next(iter(models))


async def discover(rpc, provider):
    rows = []
    targets = {}
    efforts = {}
    params = {}
    seen = set()
    while True:
        page = await rpc.call("model/list", params)
        if provider == "muse":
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
    return save(provider, rows, targets, efforts)


def acp_values(options):
    for item in options if isinstance(options, list) else ():
        if not isinstance(item, dict):
            continue
        if "options" in item:
            yield from acp_values(item.get("options"))
        elif "value" in item:
            yield item["value"]


def acp_option(configs, kind):
    """The model or effort entry of an ACP session's configOptions, or None."""
    names = ("model",) if kind == "model" else ("reasoning_effort", "effort")
    category = "model" if kind == "model" else "thought_level"
    return next((c for c in configs if isinstance(c, dict) and (c.get("category") == category or c.get("id") in names)), None)


def acp_catalog(provider, session, efforts=None):
    """Save an ACP session's models. efforts maps a model to the levels it was seen to offer; without it only
    the session's current model has the effort levels the session lists, since ACP lists them for that model alone."""
    if not isinstance(session, dict):
        return None
    configs = session.get("configOptions")
    configs = [c for c in configs if isinstance(c, dict)] if isinstance(configs, list) else []
    model = acp_option(configs, "model") or {}
    effort = acp_option(configs, "effort") or {}
    legacy = session.get("models")
    legacy = legacy if isinstance(legacy, dict) else {}
    avail = legacy.get("availableModels")
    offered = list(acp_values(model.get("options"))) or [
        r["modelId"] for r in (avail if isinstance(avail, list) else ())
        if isinstance(r, dict) and "modelId" in r
    ]
    current = model.get("currentValue") or legacy.get("currentModelId")
    if efforts is None:
        efforts = {current: list(acp_values(effort.get("options")))}
    return save(provider, [(value, efforts.get(value, []), value == current) for value in offered])
