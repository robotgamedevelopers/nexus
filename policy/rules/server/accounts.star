"""The rpc driver's tables (docs/driver-protocol.md, "The driver's tables"): the data the driver works from, served
to it by the server (the `driver_tables` event): in NEXUS_DRIVER_TABLES when it starts, and in a `tables` message
when these rules change while it runs. Glenn, 2026-11-30: "Ideally we make Nexus.app as small as possible, with
everything in starlark and data"; every AI on a harness runs from the same table, by construction.

DRIVER_TABLES is a plain literal (strings, numbers, booleans, lists and dicts): the driver's tests read it as it
stands (drivers/rpc/served_tables.py), so it holds no expression. A regular expression in it is RE2 as well as
Python's (no lookaround, no backreference): Go harnesses refuse anything else (policy/native, driver_tables test).
"""

DRIVER_TABLES = {
    # The driver's deadlines and the one fix for each step of a check (docs/driver-protocol.md, "Checking that a
    # driver can start").
    "check": {
        # How long a host kept for its sub-agents waits, once none runs, for the turn its harness begins itself to
        # give the AI their results, before it is ended, in seconds. Muse begins it within a second of the last
        # result; a judgement (models/RpcWake.tla Timeout).
        "idle_grace": 30,
        # How long the harness's no-model start in a check (its --version) may take before it counts as hung, in
        # seconds.
        "deadline": 10,
        "fixes": {
            "arguments": "Correct this AI's line in the server's drivers file.",
            "definition": "Start the driver through the Nexus AI launcher named in the drivers file, which supplies " +
                          "the AI's instructions on a private descriptor.",
            "account": "Make the account's directory under ~/.nexus/server/harness owned by the server's user and " +
                       "private (mode 0700).",
            "limit": "Run this AI on a Mac, where this harness can enforce the limit, or set its \"limit\" to false " +
                     "in ais.json (refused for an AI with an API-billed account).",
        },
    },
}

def driver_tables(config):
    return DRIVER_TABLES
