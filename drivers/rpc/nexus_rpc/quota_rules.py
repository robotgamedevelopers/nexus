"""The installed quota and plan table. Claude's build copies the same file beside its driver."""

import json
from pathlib import Path


_MAX_MINUTES = 525600  # Same window bound as drivers/claude/src/quota.ts.


def _text(value):
    return isinstance(value, str) and bool(value.strip())


def normalize_plan(plan):
    return "".join(c for c in plan.lower() if c not in " _-")


def _invalid(path, reason):
    raise RuntimeError(f"Invalid quota.json at {path}. {reason}, then rebuild the RPC driver.") from None


def _object(value, path):
    if not isinstance(value, dict):
        _invalid(path, "Supply an object")
    return value


def _texts(values, path, *, plans=False):
    if not isinstance(values, list) or not values:
        _invalid(path, "Supply a nonempty list of strings")
    for i, value in enumerate(values):
        if not _text(value):
            _invalid(f"{path}[{i}]", "Supply a nonempty string")
        if plans and value != normalize_plan(value):
            _invalid(f"{path}[{i}]", "Use lowercase plan names without spaces, underscores or hyphens")


def _minutes(value, path):
    if type(value) is not int or not 0 < value <= _MAX_MINUTES:
        _invalid(path, f"Supply whole minutes from 1 to {_MAX_MINUTES}")


def _validate(table):
    _object(table, "$")
    days = table.get("maxResetDays")
    if type(days) is not int or not 0 < days <= _MAX_MINUTES // 1440:
        _invalid("maxResetDays", f"Supply whole days from 1 to {_MAX_MINUTES // 1440}")
    _texts(table.get("disallowedPlans"), "disallowedPlans", plans=True)
    rules = _object(table.get("harnesses"), "harnesses")
    for name in ("codex", "grok", "antigravity", "muse"):
        if name not in rules:
            _invalid(f"harnesses.{name}", "Supply the missing harness row")
    # Plan and phrase comprehensions also consume these fields on optional rows.
    for name, row in rules.items():
        path = f"harnesses.{name}"
        _object(row, path)
        for key in ("plans", "failurePrefixes"):
            if name in ("codex", "grok", "antigravity") or key in row:
                _texts(row.get(key), f"{path}.{key}", plans=key == "plans")
        if name == "codex" or "personalPlans" in row:
            _texts(row.get("personalPlans"), f"{path}.personalPlans", plans=True)
    for name in ("codex", "muse"):
        if not _text(rules[name].get("quotaCode")):
            _invalid(f"harnesses.{name}.quotaCode", "Supply a nonempty quota code")
        _minutes(rules[name].get("weekMinutes"), f"harnesses.{name}.weekMinutes")
    _minutes(rules["codex"].get("sessionMinutes"), "harnesses.codex.sessionMinutes")
    _texts(rules["codex"].get("windows"), "harnesses.codex.windows")
    _texts(rules["antigravity"].get("wholeNotices"), "harnesses.antigravity.wholeNotices")
    _texts(rules["grok"].get("quotaCodes"), "harnesses.grok.quotaCodes")
    periods = rules["grok"].get("periods")
    if not isinstance(periods, list) or not periods:
        _invalid("harnesses.grok.periods", "Supply a nonempty list of periods")
    for i, period in enumerate(periods):
        path = f"harnesses.grok.periods[{i}]"
        _object(period, path)
        for key in ("minDays", "maxDays"):
            value = period.get(key)
            if type(value) not in (int, float) or not 0 <= value < float("inf"):
                _invalid(f"{path}.{key}", "Supply a finite nonnegative day count")
        if period["maxDays"] < period["minDays"]:
            _invalid(f"{path}.maxDays", "Use a maximum at least as large as minDays")
        _minutes(period.get("minutes"), f"{path}.minutes")


try:
    _TABLE = json.loads(Path(__file__).with_name("quota.json").read_text(encoding="utf-8"))
except OSError:
    raise RuntimeError("Cannot read quota.json beside the RPC driver. Reinstall the driver.") from None
except ValueError:
    _invalid("$", "Supply valid UTF-8 JSON")

_validate(_TABLE)
RULES = _TABLE["harnesses"]
LATEST_RESET_SECONDS = _TABLE["maxResetDays"] * 24 * 3600
DISALLOWED_PLANS = frozenset(_TABLE["disallowedPlans"])
PERSONAL_PAID_PLANS = frozenset(RULES["codex"]["personalPlans"])
PAID_PLANS = {name: frozenset(row["plans"]) | frozenset(row.get("personalPlans", ()))
              for name, row in RULES.items() if "plans" in row}
