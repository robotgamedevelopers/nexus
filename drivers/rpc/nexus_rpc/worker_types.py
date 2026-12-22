"""Child agents on any of the AI's models, at any effort it chooses, medium by default (the owner, 2026-12-18: "we
should let AIs launch child agents in any of their models, and at any effort level they want (default medium)").

A harness whose sub-agent tool takes no model or effort of its own is given generated sub-agent types, one per model
the account offers and one per effort it offers that model at, written from the account's model catalog
(catalog.account_path), never from a hand list:

- worker_types: <prefix><model> at medium (else the model's default effort, else its first) and <prefix><model>-<effort>
  for each effort; Muse's room agents (muse_account) use it. Antigravity has none: agy 1.6.0 takes
  only tier names (inherit, flash_lite, flash, pro) as a definition's model, and drops a definition that names a model id.
- effort_types: <base> at medium and <base>-<effort> for each effort of one model; Grok's (grok_account) use it, for
  Grok has one model (Grok 4.7, which xAI only versions: the owner, 2026-12-18).

A type name is lowercase letters, digits and hyphens (a model id's dots and other marks become hyphens), at most 128
characters, so it is a safe file name and agent name in every harness; an id or effort that is not safe is never
written. The words every such AI is told are child-choice.txt, beside this file, read by the Claude driver too."""

import re
from pathlib import Path

DEFAULT_EFFORT = "medium"
_MODEL_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}\Z")
_EFFORT = re.compile(r"[a-z]{1,16}\Z")
_TYPE_NAME = re.compile(r"[a-z][a-z0-9-]{0,127}\Z")


def child_choice():
    """The words every AI with a choice of child model and effort is told (child-choice.txt, one line)."""
    return Path(__file__).with_name("child-choice.txt").read_text(encoding="utf-8").strip()


def slug(model):
    """`model` as a type name's part: lowercase, each run of other marks one hyphen ("muse-spark-1.3": muse-spark-1-3)."""
    return re.sub(r"[^a-z0-9]+", "-", model.lower()).strip("-")


def offered(catalog):
    """[(model, [efforts], default effort or "")] of `catalog` (a catalog.model_catalog dict, or anything else: none),
    in its order, each model id and effort safe (_MODEL_ID, _EFFORT); the default is medium where the model offers it,
    else the catalog's default for it, else its first effort, else "" (a model with no effort levels)."""
    if not isinstance(catalog, dict) or not isinstance(catalog.get("models"), dict):
        return []
    models = catalog["models"]
    order = catalog.get("order") if isinstance(catalog.get("order"), list) else list(models)
    defaults = catalog.get("default_efforts") if isinstance(catalog.get("default_efforts"), dict) else {}
    out, seen = [], set()
    for model in order:
        levels = models.get(model) if isinstance(model, str) else None
        if not isinstance(model, str) or model in seen or not _MODEL_ID.fullmatch(model) or not isinstance(levels, list):
            continue
        seen.add(model)
        efforts = list(dict.fromkeys(level for level in levels if isinstance(level, str) and _EFFORT.fullmatch(level)))
        default = (DEFAULT_EFFORT if DEFAULT_EFFORT in efforts
                   else defaults.get(model) if defaults.get(model) in efforts else efforts[0] if efforts else "")
        out.append((model, efforts, default))
    return out


def worker_types(catalog, prefix=""):
    """{type name: (model, effort)} for every model of `catalog` and every effort it offers that model at: <prefix><slug>
    at its default (offered: medium first), and <prefix><slug>-<effort>; effort is "" for a model with no levels. A name
    two models would share goes to the first."""
    types = {}
    for model, efforts, default in offered(catalog):
        base = prefix + slug(model)
        for effort in efforts:
            types.setdefault(f"{base}-{effort}", (model, effort))
        types.setdefault(base, (model, default))
    return {name: run for name, run in types.items() if _TYPE_NAME.fullmatch(name)}


def effort_types(efforts, base):
    """{type name: effort}: `base` at medium (else the first of `efforts`), and <base>-<effort> for each safe effort."""
    levels = list(dict.fromkeys(e for e in efforts or () if isinstance(e, str) and _EFFORT.fullmatch(e)))
    types = {base: DEFAULT_EFFORT if DEFAULT_EFFORT in levels or not levels else levels[0]}
    for effort in levels:
        types[f"{base}-{effort}"] = effort
    return {name: effort for name, effort in types.items() if _TYPE_NAME.fullmatch(name)}


def model_efforts(catalog, model=None):
    """The efforts `catalog` offers `model`, else those of its first model that has any (Grok: one model)."""
    rows = offered(catalog)
    for name, efforts, _ in rows:
        if name == model and efforts:
            return efforts
    return next((efforts for _, efforts, _ in rows if efforts), [])


def account_catalog(harness, account):
    """The account's cached model catalog (catalog.account_path), or None when it has none yet (or no account): the
    generated types already written are then kept as they are."""
    from .catalog import account_path, read_cache
    if not isinstance(account, str) or not account:
        return None
    try:
        return read_cache(account_path(harness, account)) or None
    except ValueError:
        return None
