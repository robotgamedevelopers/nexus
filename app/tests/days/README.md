# Desktop days

Each seed runs the unified engine with a desktop over in-memory WindowSync.
Five subprocesses speak scripted Claude, Codex, Antigravity, Grok and Muse
protocols. A temporary directory holds the roster, account fixtures and store.
The runner requires the engine to reach its planned kill with a saved sequence
number before it opens the store in a new process.

Seeds 1–5 rotate each harness through all five roles. They cover peer steer
and draft recovery, stop with mail waiting, a person's steer and a restart,
clear and driver death, and reconnect during a reply followed by a server cut.
Every run also exercises a full transport queue, a sign-in request, idle time
and the first-hour checks with the Prax painter. Time advances on a simulated
clock. These are Linux desktop tests. The native Mac launcher, real sleep and
live providers are outside their scope.

## Run from the repository root

Use a Linux Clang unified build with NEXUS_PRAX_WINDOW=ON. The PR runs the
five rotating seeds in parallel. Nightly runs seeds 1–80 in eight groups,
including the rotations. The later seeds shuffle the roles.

```sh
cmake --build build --target app_engine_days_test
bash .github/ctest.sh --test-dir build -LE '^nightly$' -R '^app_engine_days_' -j5 --output-on-failure
bash .github/ctest.sh --test-dir build -L '^nightly$' -R '^app_engine_days_nightly_' -j8 --output-on-failure
```

To repeat a failure, use the seed printed after `Desktop day` in the log.
For example, to repeat seed 17, run

```sh
python3 -I app/tests/days/run.py build/app/app_engine_days_test "$PWD" 17
```

## Checks during integration

The file and early-input checks build with `prompt_file.h`. The import hold
and handover checks build with `import_hold.h`. When the account-switch test
target is present, switching Codex to a second account must succeed. Earlier
builds must explicitly refuse that switch and keep the original account.
The Claude switch is always exercised. Remove these build conditions once
all three features land together on v2.
