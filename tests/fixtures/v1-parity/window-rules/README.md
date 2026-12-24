# v1 parity fixture: the window's rules (keys, commands, words, /help)

What v1.0.80's own rules answered for a set of made-up window states, compared case by case with v2's by
`app_window_rules_test` (app/tests/window_rules_test.cpp).

- `gen_cases.py` writes `cases.json`: 720 questions, each `{id, event, state, layer}`. `event` is one of v1's
  (`window`, `prompt_key`, `help`, `overlay`, `lock`, `quote_width`, `quote_marks`), `state` what v1's window passed and
  `layer` a person's settings over the shipped ones. Names, addresses and words are invented.
- `expected.json` holds v1's answers. It is recorded, never edited:

      app_window_rules_test <repo> --record > expected.json

  runs `policy/rules/client/window.star` and `accounts.star` (byte for byte v1.0.80's: `git diff v1.0.80 -- policy/rules`
  is empty) with `policy/rules/config.json` and the case's layer merged over it as v1's reader merged it, in the
  Starlark host v2's engine uses. When the v1 tree is removed, the record stays.
- `shipped-config` is `config.json` without the settings only the server reads.

Two things are left out of a comparison. A window answer's bindings are compared as a set (one a chord; v1's order came
from map order). The settings an answer passes on unchanged are compared in the cases marked `full` and in
`shipped-config`, and left out of the rest.

The prompt's table (docs/ui-configuration.md, "Prompt controls") is LOCKED: the `send-*` cases hold every key, draft,
held, busy and queued state of it, and the test names its rows a second time.
