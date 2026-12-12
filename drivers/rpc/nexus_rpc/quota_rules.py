"""The installed quota and plan table. Claude's build copies the same file beside its driver."""

import json
from pathlib import Path

try:
    _TABLE = json.loads(Path(__file__).with_name("quota.json").read_text(encoding="utf-8"))
    RULES = _TABLE["harnesses"]
    _DAYS = _TABLE["maxResetDays"]
    if type(_DAYS) is not int or _DAYS <= 0:
        raise ValueError("maxResetDays must be a positive integer")
    LATEST_RESET_SECONDS = _DAYS * 24 * 3600
    DISALLOWED_PLANS = frozenset(_TABLE["disallowedPlans"])
    PERSONAL_PAID_PLANS = frozenset(RULES["codex"]["personalPlans"])
    PAID_PLANS = {name: frozenset(row["plans"]) | frozenset(row.get("personalPlans", ()))
                  for name, row in RULES.items() if "plans" in row}
except OSError:
    raise RuntimeError("Cannot read quota.json beside the RPC driver. Reinstall the driver.") from None
except (ValueError, KeyError, TypeError, AttributeError):
    raise RuntimeError("Invalid quota.json. Check maxResetDays and the harness plan rules, "
                       "then rebuild the RPC driver.") from None
