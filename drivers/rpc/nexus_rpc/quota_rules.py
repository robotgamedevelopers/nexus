"""The installed quota and plan table. Claude's build copies the same file beside its driver."""

import json
from pathlib import Path

_TABLE = json.loads(Path(__file__).with_name("quota.json").read_text(encoding="utf-8"))
RULES = _TABLE["harnesses"]
LATEST_RESET_SECONDS = _TABLE["maxResetDays"] * 24 * 3600
DISALLOWED_PLANS = frozenset(_TABLE["disallowedPlans"])
PERSONAL_PAID_PLANS = frozenset(RULES["codex"]["personalPlans"])
PAID_PLANS = {name: frozenset(row["plans"]) | frozenset(row.get("personalPlans", ()))
              for name, row in RULES.items() if "plans" in row}
