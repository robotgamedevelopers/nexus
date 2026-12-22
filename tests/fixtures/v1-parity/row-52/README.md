# v1 parity fixture: PORTS row 52

Row 52 of PORTS.md: v1.0.72, PR #1764 (main `30a4f4281`, "Defer automatic config pushes during macOS background
startup"), behaviour "Automatic config pushes are deferred during macOS background startup", v2 home A12
`app/edges/` (config repo) with S5; done check "A background-start test sees no push until the deferral ends, then one
push". Taken offline from main `01058c7a` with `git show` (the same at v1.0.80, `6f6b54693`); all data is synthetic (accounts `work`/`cx`/`home`, AI `ada`)
and every remote is a local bare repository: no network, no credentials, no keychain.

`cases.tsv` is a step script (op list at its head): 5 cases, 52 steps. Where each expectation comes from (main 01058c7a, the same at v1.0.80):

| Case | What | Source |
|---|---|---|
| A | login session: `deferStartupPush("login")` is false, the push stays wanted and goes out | `src/server/config_repo.h:145-150` (`macSession == "login"` returns false); `tests/accounts/config_repo_test.cpp:343` |
| B | background session: deferred once, push cleared, notes cleared, history kept locally, remote untouched; the next edit pushes both commits | `config_repo.h:146-149`; `src/server/server.cpp:1084-1091` (log line, exact text); `config_repo_test.cpp:335-351` (block from line 335) |
| B6/B17 | the reply note on a commit with a remote | `src/server/config_repo.cpp:662-666` |
| B18 | push result text `pushed to <url>` | `config_repo_test.cpp:349`; `docs/accounts.md:956-959` |
| C | logging in alone does not retry | `docs/accounts.md:961-964` ("Logging in alone does not trigger a retry") |
| D | no remote: nothing wanted (`pushWanted_` is set only with a remote URL), so no deferral and no log | `config_repo.cpp:662-666`; `server.cpp:1087` (`pushWanted() &&` guard) |
| E | idempotence: a second deferral answers false | `config_repo_test.cpp:344-346` |

Session values are v1's `install::thisSession()` (`src/server/install.cpp:184-203`): `"login"` when the caller's
security session has graphic access (macOS) or the process is under `user@<uid>.service` (Linux), else
`"background"`. The deferral itself runs only on macOS (`#if defined(__APPLE__)`, `server.cpp:1084`); a Linux
background start pushes at once. The fixture's `startup` op stands for the macOS path.
