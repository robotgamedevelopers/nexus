"""The driver's tables: the data it works from, served by the server's rules (policy/rules/server/accounts.star, the
`driver_tables` event; docs/driver-protocol.md "The driver's tables"). The server gives them in NEXUS_DRIVER_TABLES when
it starts a driver, and again in a `tables` message when its rules change while the driver runs; every AI on a
harness works from the same table. A driver started without them refuses to start, and says why."""

import json
import os

VARIABLE = "NEXUS_DRIVER_TABLES"
MISSING = ("The server served no driver tables. Start the driver from a Nexus server of the same build, whose rules "
           "serve them (nexus-server check-ais names the reason).")


def _number(value):
    return type(value) in (int, float) and value > 0


def _check(tables):
    check = tables.get("check")
    if not isinstance(check, dict) or not _number(check.get("idle_grace")) or not _number(check.get("deadline")):
        raise ValueError("The driver tables' check needs idle_grace and deadline, in seconds.")
    fixes = check.get("fixes")
    if not isinstance(fixes, dict) or not all(isinstance(fixes.get(step), str) and fixes[step]
                                              for step in ("arguments", "definition", "account", "limit")):
        raise ValueError("The driver tables' check needs a fix for each step.")


SECTIONS = (_check,)
_tables = None


def load(value):
    """Adopts `value`, the tables as an object or its JSON text, once every section is whole; otherwise ValueError, and
    the tables in use stay."""
    global _tables
    if isinstance(value, (str, bytes)):
        value = json.loads(value)
    if not isinstance(value, dict):
        raise ValueError("The driver tables must be an object.")
    for section in SECTIONS:
        section(value)
    _tables = value


def get(section):
    """One section of the tables in use: the ones the server gave at the start (NEXUS_DRIVER_TABLES), or since."""
    if _tables is None:
        text = os.environ.get(VARIABLE)
        if not text:
            raise ValueError(MISSING)
        load(text)
    return _tables[section]
