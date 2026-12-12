"""The installed quota and plan table. Claude's build copies the same file beside its driver."""

import json
from pathlib import Path


_MAX_MINUTES = 525600  # Same window bound as drivers/claude/src/quota.ts.


def _text(value):
    return isinstance(value, str) and bool(value.strip())


def _texts(values):
    if not isinstance(values, list) or not values or not all(map(_text, values)):
        raise ValueError("expected a nonempty list of names or phrases")


def _minutes(value):
    if type(value) is not int or not 0 < value <= _MAX_MINUTES:
        raise ValueError("invalid quota window")


def _validate(table):
    days = table["maxResetDays"]
    if type(days) is not int or not 0 < days <= _MAX_MINUTES // 1440:
        raise ValueError("invalid reset horizon")
    _texts(table["disallowedPlans"])
    rules = table["harnesses"]
    # Plan and phrase comprehensions also consume these fields on optional rows.
    for name, row in rules.items():
        if not isinstance(row, dict):
            raise ValueError("invalid harness row")
        for key in ("plans", "failurePrefixes"):
            if name in ("codex", "grok", "antigravity") or key in row:
                _texts(row[key])
        if name == "codex" or "personalPlans" in row:
            _texts(row["personalPlans"])
    for name in ("codex", "muse"):
        if not _text(rules[name]["quotaCode"]):
            raise ValueError("invalid quota code")
        _minutes(rules[name]["weekMinutes"])
    _minutes(rules["codex"]["sessionMinutes"])
    _texts(rules["codex"]["windows"])
    _texts(rules["antigravity"]["wholeNotices"])
    _texts(rules["grok"]["quotaCodes"])
    periods = rules["grok"]["periods"]
    if not isinstance(periods, list) or not periods:
        raise ValueError("missing Grok periods")
    for period in periods:
        low, high = period["minDays"], period["maxDays"]
        if (type(low) not in (int, float) or type(high) not in (int, float)
                or not 0 <= low <= high < float("inf")):
            raise ValueError("invalid Grok period")
        _minutes(period["minutes"])


try:
    _TABLE = json.loads(Path(__file__).with_name("quota.json").read_text(encoding="utf-8"))
    _validate(_TABLE)
    RULES = _TABLE["harnesses"]
    _DAYS = _TABLE["maxResetDays"]
    LATEST_RESET_SECONDS = _DAYS * 24 * 3600
    DISALLOWED_PLANS = frozenset(_TABLE["disallowedPlans"])
    PERSONAL_PAID_PLANS = frozenset(RULES["codex"]["personalPlans"])
    PAID_PLANS = {name: frozenset(row["plans"]) | frozenset(row.get("personalPlans", ()))
                  for name, row in RULES.items() if "plans" in row}
except OSError:
    raise RuntimeError("Cannot read quota.json beside the RPC driver. Reinstall the driver.") from None
except (ValueError, KeyError, TypeError, AttributeError):
    raise RuntimeError("Invalid quota.json. Check maxResetDays and the harness quota and plan rules, "
                       "then rebuild the RPC driver.") from None
