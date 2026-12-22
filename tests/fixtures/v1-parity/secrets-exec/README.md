# secrets-exec v1 parity

`gen_cases.py` writes `cases.json`. That file is the v1 record. Do not hand-edit it; run the generator.

`overrides.json` names each deliberate v2 difference, including admin-only secrets exec with no per-name grants. `app_tools_real_test` prints `differ from v1: <name>: <reason>` for each one.
