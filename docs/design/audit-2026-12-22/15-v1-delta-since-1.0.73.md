# What v1 changed after 1.0.73, and what v2 has to match

v2 last merged main at `01058c7a5` (release 1.0.73, 2026-12-15). This report lists every first-parent change on `origin/main` after it, up to `ce84b33be`. There are 66 changes. Each one was checked against `origin/v2` with `git grep` under `app/`, `core/` and `scripts/`. The one-line table is in [15-v1-delta.tsv](15-v1-delta.tsv).

## Summary

**Counts.** 39 changes alter behaviour that a person or an AI can see (B). 2 fix v1-only machinery (F). 25 are tests, models, CI, docs or version bumps (T). The release merge for 1.0.74 (`71334bca5`) is counted once. It carries four separate Grok driver behaviours, so the table gives it four rows.

**Releases.** 1.0.74 is `71334bca5`. 1.0.75 is `5696c8466`. 1.0.76 is `e93de2594` and holds the 16 changes before it. 1.0.77 is `772c9ba61` and holds 36 changes. 1.0.78 is `f7da68f79` (one change), 1.0.79 is `8208ed488` (one) and 1.0.80 is `6f6b54693` (one). Four changes landed after 1.0.80: `71006c6cd`, `e4d62886f`, `73f5e722b` and `ce84b33be`. The release merges from 1.0.76 to 1.0.80 only change the version. The 1.0.74 and 1.0.75 merges carry code.

**v2 already tracks most of this, but outside the swap table.** On 2026-12-20, commit `5918471ad` on v2 added `docs/v2-v1-coverage.md`. It maps 65 of these 66 changes, through `73f5e722b`, to 21 tasks named `t-v2-<area>` in `docs/roadmap.sexp`, lines 736 to 776. Those tasks sit in the v2 milestone table of `docs/ROADMAP.md` (about lines 299 to 319), and all of them are open. The swap table of 2026-12-22 links to only two of them. Row 1.6 (`ws-sp-bus-tools`) includes `t-v2-restart`, and row 5.7 (`sp-grants`) is `t-v2-grants`. The other 19, from `t-v2-grok-results` to `t-v2-checks`, appear in no swap row. Those are the stall watch, keychain-free git, the ssh guard, the kill guard, Muse approvals and admission, Grok workers, Antigravity tools, children's model and effort, job reconciling, deploy logins, the wall additions and housekeeping. The coverage ledger also ends at `73f5e722b`, so the Claude login renewal fix (`ce84b33be`) is in no v2 plan at all.

**Behaviour v1 now has that v2 lacks, most important first:**

1. **Housekeeping can delete kept work.** On v1, a `.nexus-keep` file anywhere inside a cleanup candidate keeps the whole candidate (`b8713e11d`). v2 reads the mark only at the candidate's top folder (`app/jobs/housekeep.cpp:516`), and its tree walk does not look for it (`sum_tree_at`, `:383`). A folder that is kept on v1 would be deleted on v2. No row covers this.
2. **No guard keeps an AI's git away from the person's keychain.** On v1, every AI's git runs with an empty `credential.helper`, `GIT_TERMINAL_PROMPT=0` and askpass set to false (`a6a3c4b83`), because keychain dialogs had appeared on the person's screen. v2 removes the askpass variables (`app/wall/policy.cpp:353`) and adds only `core.hooksPath` (`:1316`). The person's `osxkeychain` helper still applies. No row covers this.
3. **The admin AI's shell has no guards.** v1 added two PreToolUse hooks, wired in `drivers/claude/src/wall.ts:986-987`. One refuses an ssh, scp, rsync or git-over-ssh that does not prove its own key and could offer the person's keys (`4a7f49823`). The other refuses a pkill, killall or kill that would hit nexus's own processes (`b49725b23`). v2 has no PreToolUse hook anywhere in `app/`. Row 1.13 makes the wall the guard, but the admin AI is not walled, so these hooks are its only guard. No row covers this.
4. **Stalled turns and truthful receipts.** On v1, a turn that has been quiet for 20 minutes while two or more messages wait unanswered is shown as stalled, and the admin AI is woken (`86902f63b`). A message written to a driver but not yet taken in by its harness gets the receipt WRITTEN, not DELIVERED (`9aa0d3be4`). v2 has neither: there is no stall watch, and the bus has no written stage (`app/bus/codec.cpp:417`). Row 2.10 touches delivery but does not mention the harness taking a message in. No row covers stalls.
5. **Muse can wedge v2.** v1 now finds and decides Muse approvals that Muse never asked about (`09215b643`). It also waits and resends when Muse refuses a command because its host admission is full, instead of ending the turn (`e4d62886f`). v2 has neither. Row 2.4 partly covers approvals. Row 2.13 asks only that the admission conflict be said plainly, while v1 now waits it out.
6. **Grok workers.** On v1, a worker turn that did not end with `end_turn` is refused and never counted as finished (`a82f511e5`). A worker's bare tool name is let through (`99989672d`). A cancel after a refused tool ends the turn, not the session (`71334bca5`). The batch tool takes an `effort` field. v2 counts every worker prompt result as finished (`app/drivers/grok_batch.cpp:1041`), refuses bare names (`:927`) and has no `effort` field. No row covers this.
7. **Antigravity's duplicate tools.** v2 writes `room/.agents/mcp_config.json` when it sets up the room (`app/drivers/wall_spec.cpp:645`) and also passes the server in `session/new` (`app/drivers/adapters.cpp:1926`). That is the 1.0.73 order, which made agy list `nexus_project` twice and rename one copy to `nexus_project_<hash>`. v1 fixed the order (`018b40f0d`) and answers the alias (`52c3cf58c`). v2 does neither. Row 1.16 writes the room but does not say when.
8. **Claude login renewal.** Claude Code 2.1.353 broke v1's token renewal, and the harness update could not find the helper. Both were fixed in `ce84b33be`, after 1.0.80. v2 has no renewal helper, and no v2 document mentions this change.
9. **Choosing a child's model and effort.** On v1, every harness's children may run on any model at any effort, medium by default (`836949580`). v1 also counts a Claude workflow as the agents it runs (`d978f002c`). v2 has neither. Row 2.11 covers showing children, not choosing their model or effort.
10. **Jobs and logins on other machines.** v1 added a deploy-login action to `nexus_ssh` (`c7c0f4807`), a cap on a job's output file (`605aae250`), checks of unknown jobs when an AI returns (`e6ded74b0`, `b7ceed2eb`), a list of hosts with no AI login (`b74f35a7e`, `b5f7bab6c`, `1f4d53edf`) and `secrets` for `nexus_fleet` (`076cbed36`). v2 has none of these. Rows 1.5, 1.9 and 1.12 cover the tools in general but name none of these.
11. **Smaller gaps.** The wall does not allow the Metal Toolchain cryptex mount (`891ecba74`). The root rule treats sed and awk programs as paths (`d4e62d673`). The packaged fleet plays are pinned two releases behind (v2.0.123 on v2, v2.0.152 on main, `7a71968ca`). Codex turn failures give a less complete cause (`e6ded74b0`). nexus_bus_status has no `restart` action, which row 1.6 already lists.

**Items that need a new row, or a named addition to an existing one:** nested keep marks in housekeeping, keychain-free AI git, the admin hooks (ssh identity and kill), the stall watch with the WRITTEN receipt, Grok worker correctness (end_turn, bare names, refused cancel, nexus_board, effort), Codex failure cause and keeping the host on a refused turn, children's model and effort with workflow counting, the nexus_ssh login action, the Metal cryptex in the wall, sed and awk in the root rule, the fleet play pin, and Claude login renewal. Rows to amend: 2.13 (Muse now waits, it does not only say so), 1.16 (the room config is written after the session opens, and the alias is answered), 1.12 (the never list, the output cap and the login action), 1.9 (jobs reconciled on return), and 2.10 (the harness-intake stage).

**Window code.** Four changes on main touch v1's window code, which v2 will carry over (rows 4.2 and 4.3):

- `2789cc01c` changes close and clear (`policy/rules/client/window.star`, `src/view.cpp`).
- `6ae51a5ae` makes tab switching press-only (`window.star`, `src/view.cpp`, `src/window_app.cpp/.h`, `docs/ui-configuration.md`).
- `680436fea` fixes the sprint board's `settled()` (`src/board.cpp/.h`).
- `b82e11fca` adds a test hook in `src/finger_scroll.h`.

The legacy v1 tree on v2 is frozen at 1.0.73. It still repeats tab switching (`policy/rules/client/window.star:1344` on v2) and still has `clear_local`. v2's `docs/ui-configuration.md:333`, which row 4.5 calls the locked table, also still says tab switching repeats. **The port must take the window code and docs/ui-configuration.md from origin/main, not from v2's legacy copy.** Otherwise it brings back the racing tab switch that Glenn ruled out on 2026-12-17.

**Already present on v2:** the batch refilling when a native child ends (`grok_batch.cpp:1196`), no worker deadline by default (`grok_batch.h:355`), the friend-note live child count (`app/bus/presence.cpp:29`, ported in `7699a8c02`), the procfs install fix (carried over by `62d018bcc`), and the removal of the 256-task batch cap (`app/broker/batch_tool.h:11`). Paid extra usage is silent on v1 now, and v2 has no such message at all, so the two agree.

## Recorded parity data and tool schemas

**`tests/fixtures/` on main.** Main has no `tests/fixtures` directory, and no commit in the range adds one. The parity fixtures exist only on v2 (`tests/fixtures/v1-parity/`), and every suite's README or test names main `01058c7a` (1.0.73) as its source. The fixture-like files that changed on main are:

- `drivers/rpc/fixtures/muse-1.4.25-approval-burst-unasked.json`, new in `09215b643`.
- `drivers/rpc/fixtures/antigravity-1.6.1-mcp-server-names.json`, new in `018b40f0d`.
- `tests/driver/no_keychain_cases.json`, new in `a6a3c4b83`.
- `tests/wall/root-commands.txt`, which gained 20 rows in `d4e62d673`.

v2 has none of these four.

**Tool schema and description changes.** All of them are in `drivers/rpc/nexus_rpc/tools.json`, which both v1 drivers read:

| Tool | What changed | Change |
|---|---|---|
| `nexus_ssh` | Action `login` and field `login`. New wording for `command`, `timeoutSeconds` (login has no default) and `path` (login's stdin). One sentence added to the description. | `c7c0f4807` |
| `nexus_bus_status` | Action `restart`. The description's `who` states now include "stalled: quiet, messages unanswered". | `86902f63b` |
| `nexus_secrets` | The description now names `secrets.exec-name.<NAME>`. | `b39265209` |
| `nexus_fleet` | New field `secrets`, a list of strings. | `076cbed36` |
| `nexus_board` | New tool, help only, served to Grok with child batches. | `71334bca5` |
| `nexus_child_batch` | The description is now "Run independent Grok workers in parallel with automatic refill, results and cancel." Tasks gained an `effort` field. | `71334bca5`, `836949580` |

v1's `nexus_child_batch` schema still says `maxItems: 256` for tasks, even though `73f5e722b` removed the 256-task cap from the code. That is a mismatch inside v1 itself. v2 has already dropped the limit from its schema. The prefix token budgets in `drivers/claude/test/unit/prefix.test.ts` and `drivers/rpc/test_prefix.py` went up three times (`86902f63b`, `076cbed36`, `836949580`). New startup text also arrived: `drivers/rpc/nexus_rpc/child-choice.txt`, `drivers/claude/src/startup-text.ts`, and the new Grok tools line in `drivers/rpc/nexus_rpc/driver.py`.

**Parity suites whose recorded answers are now stale.** I matched each suite against the exact strings that changed. Matching by file name is not enough, because nearly every suite cites `src/sync/hub.cpp`, `src/server/drivers.cpp` or `tools.json`, and all three changed. By string:

- **board.** `tests/fixtures/v1-parity/board/cases.json:1611` and `:1621` expect "You have 50 notes on the board, the most one AI may have". v1 removed that cap in `73f5e722b`.
- **own.** `own/cases.json:1568` and `:1618` expect "You hold 32 declarations, the most there may be". That cap is also removed.
- **timers.** `timers/cases.json` expects the refusal of a 51st timer. The suite already has a `--current-v1` mode (`tests/behaviour/v1-parity/timers/timers_parity_test.cpp:332-341`, test `timers_current_v1`) that expects the timer to be accepted. v2's code still refuses it (`app/bus/types.h:23`), so the current-v1 test should fail today.
- **bus-blob.** `bus-blob/cases.txt:93`, `:121` and `:137` record the 50-timer and 50-note refusals.
- **child-batch.** `child-batch/cases.json:22` has the old description, `:38` has `maxItems 256`, and `:1083` has "submit accepts at most 256 tasks per batch (got 257)". The task schema there has no `effort`. Its "worker failed" cases should be checked against `1cddd98de` (a timeout now gives its length, and an error with no text is named by its type) and `a82f511e5` (a turn that did not end with `end_turn` is refused).
- **merge.** `merge/cases.json:2951` and `:2971` record nexus_bus_status's list of valid actions, which ends "notify, start, name". v1 now says "notify, start, restart, name" (`drivers/rpc/nexus_rpc/bus_tool.py:78`).
- **row-23.** Its README lists who states as "down or configured". v1 added "stalled". The cases themselves were not read.
- **who, tab-address, stop, bus-lease.** These record DELIVERED and QUEUED receipts. v1 now says WRITTEN when a message reached the driver but the harness has not taken it in, and adds a count to the QUEUED line while a turn holds such messages. Those cases are still right only if the recorded harness took every message in at once. I did not check that case by case.
- **own and row-13.** These record "exited by itself". That wording is unchanged when a driver really exits by itself. It changes only when a signal nexus did not send ends the driver (`b49725b23`). I did not check whether any case records that situation.
- **usage.** Its README already treats `extra_usage` as outside parity, so it is not affected.
- **ws-tools.** `ws-tools/schemas.json` copies nexus_sprint, nexus_tools and nexus_go_cache_clean from tools.json at `01058c7a`. None of those three changed.

**How to tell for the rest.** Each suite's README names the v1 source files and lines it was recorded from, and all of them name main at `01058c7a`. To check a suite: run `git diff 01058c7a5 origin/main -- <each file the README cites>`. Then search the suite's `cases.*` for each changed string. Where a generator exists (`gen_cases.py`, `generate_v1.py`, `gen_v1_*_fixture.*`), run it against a checkout of origin/main and diff the output with the recorded file. I did neither, because this task was read only. The suites whose cited files changed are asked, board, bus-blob, bus-lease, cairn, duty, health, merge, notices, own, registry, reserve, restart, roadmap, rough-edge, row-02 to row-18, row-23 to row-46, row-51, row-52, row-54, row-55, row-65, row-69, sandbox, session-name, source, stop, tab-address, timers, ui, usage, who and ws-tools. Suites whose cited files did not change: child-batch (it cites only tools.json at the old revision, but the strings above are stale), credits-book, merge-close, row-30, row-41, row-47, row-53, row-67, row-68 and row-70.

## The full table

Class: B is behaviour a person or an AI can see, F is a fix to v1-only machinery, T is tests, models, CI, docs or bookkeeping. "Window" says whether the change touches Prax view code under `src/` or `policy/rules/client`. File references are on `origin/main` unless they start with `app/`, `core/` or `scripts/`, which are on `origin/v2`. I read the diff for every B row. For T rows I read the message and the file list only, and opened the diff where the class was unclear: `b82e11fca`, `f9d705315` and the install part of `cf0baa87b`.

### 1.0.74

| Change | Class | What changed for the person or AI | v1 carriers | v2 | Swap row | Window |
|---|---|---|---|---|---|---|
| 0499dc578 | T | Doc page on how the team works. | docs/how-the-team-works.md | — | — | no |
| 71334bca5 (a) | B | When nexus refuses one tool call and Grok then cancels its prompt, that turn ends with the refused tool named. The session is no longer marked broken. A later cancel after the parent resumed is told apart. | drivers/rpc/nexus_rpc/backends.py:2738 `grok_cancel_after_refusal`; driver.py:790 | absent: there is no equivalent in app/drivers. I searched "cancel" together with "refus" | needs a row | no |
| 71334bca5 (b) | B | Grok gets a help-only `nexus_board` tool that runs nothing and points to nexus_bus_status. Its startup tools line is shorter and tells it to check status before refilling. | drivers/rpc/nexus_rpc/project_tools.py:814; tools.json `nexus_board` | absent: there is no nexus_board, and app/drivers/memory_loader.cpp:514 still has the 1.0.73 tools line | needs a row | no |
| 71334bca5 (c) | B | A child batch starts queued tasks as soon as a native child ends and frees a slot. | drivers/rpc/nexus_rpc/grok_batch.py `update_native_running` | present: app/drivers/grok_batch.cpp:1196 | 1.17 | no |
| 71334bca5 (d) | B | Grok child results survive the parent's completion and idle reader changes. Queued result prompts are kept without a wake flag. | drivers/rpc/nexus_rpc/backends.py:2542 | not checked: no code by those names in app/drivers, and v2's Grok wake path was not read | 2.7 (partly) | no |

### 1.0.75

| Change | Class | What changed | v1 carriers | v2 | Swap row | Window |
|---|---|---|---|---|---|---|
| 5696c8466 | B | A turn on paid extra usage carries on, and nothing is shown. The driver writes one log line. | drivers/claude/src/driver.ts:1489 `extraUsage`; src/server/driver_messages.cpp:122 (Quiet); policy/rules/config.json | absent, which matches: v2 has no extra_usage message, so it shows nothing | none needed | no |

### 1.0.76

| Change | Class | What changed | v1 carriers | v2 | Swap row | Window |
|---|---|---|---|---|---|---|
| b82e11fca | T | TLA+ model and walk of the phone list's finger scroll. A test-only friend declaration in src/finger_scroll.h. | models/FingerScroll*.tla; src/finger_scroll.h | — | — | yes (test hook only) |
| 9649e4b3a | T | Linux notification test fixture. | tests/window | — | — | test only |
| 7c65ce372 | T | Supervisor safety check heap limit. | tests/server/CMakeLists.txt | — | — | no |
| f9d705315 | T | A Rust test pins the shipped Starlark load order, with a comment. | policy/native/src/lib.rs | — | — | no |
| 7ec911b36 | T | Roadmap text. | docs/roadmap.sexp | — | — | no |
| b8713e11d | B | A `.nexus-keep` anywhere inside a cleanup candidate keeps the whole candidate. An unreadable subfolder counts as holding one. | src/server/housekeeping_posix.cpp:177 `sumTreeAt`; src/server/housekeeping.cpp:228 `keepInside` | different: app/jobs/housekeep.cpp:516 checks the mark at the top only, and sum_tree_at (:383) has no keep flag | needs a row | no |
| 0d159ce01 | T | CI: linux-window builds at -O0. | .github | — | — | no |
| 6ed214d39 | T | Nightly Linux window at -O3. | .github | — | — | no |
| 002fa39c7 | T | Model shard placement. | .github/model-shards.txt | — | — | no |
| 278bc74f7 | T | GoalQueue trace checks the ended-work notice on resumed sends. | models, tests | — | — | no |
| c9e7d8d99 | T | Login switch trace. | models, tests, docs | — | — | no |
| cf3aa85d3 | B | The iPhone and iPad ssh key's forced command accepts only the two command shapes the link sends, and never `--dir`, which would start a server on a folder another user wrote. | tools/nexus-ios-gate:56 | absent: no gate or SSH_ORIGINAL_COMMAND handling in app/ or core/ | 4.20 | no |
| 0fa29e036 | T | Nightly first conversation of a new Mock user. | .github, tests/server | — | — | no |
| 2789cc01c | B | Closing a session always works, even while the AI works in it or mail is held for it. A final close moves held mail to the AI's next session, and its running turn is ended. /clear reaches the server when signed out (`clear_local` is gone). The refusal "This session was not closed…" is gone. | src/sync/hub.cpp:682 `closeSession`, :698; src/sync/hub_merge.cpp:554 `moveHeld`; policy/rules/client/window.star (the clear_local branch removed); src/view.cpp | different: app/sync/session_cursor.cpp:811 `close_session` drops the record without moving held mail, and nothing in app/ calls it outside tests | 4.15 (by its words "as in v1" only) | yes |
| c7c0f4807 | B | New nexus_ssh action `login`: an AI sends a command and stdin to its own forced-command deploy login, routed by the launcher, with no default deadline. | drivers/rpc/nexus_rpc/broker_tools.py:997, :1076 `own_logins`, :1094; policy/nexus_policy.py:415-420; drivers/claude/src/broker.ts; tools.json | absent: app/broker/mcp_server.cpp:192 offers run, wait, copy_to and copy_from | needs a row (or extend 1.12) | no |
| e93de2594 | T | Version 1.0.76. | CMakeLists.txt | — | — | no |

### 1.0.77

| Change | Class | What changed | v1 carriers | v2 | Swap row | Window |
|---|---|---|---|---|---|---|
| cf0baa87b | T | The fleet runs the nightlies between 01:00 and 07:00 Eastern, using a new nexus-nightly helper (installed beside the server, src/server/setup.cpp kHelpers). The installer recognises its own child under a private procfs. | tools/nightly; src/server/install.cpp; src/server/setup.cpp | present for install.cpp (carried over by 62d018bcc on v2); the nightly part is row 0.2 | 0.2 | no |
| 8230030c8 | T | Optional ML-DSA-44+Ed25519 signing for the iOS in-app ssh. It is off, and nothing a person sees changes. | src/link/inapp_ssh.cpp, inapp_ssh.h:21 | absent | 4.20 | no |
| b74f35a7e | B | Each non-admin AI signs fleet ssh with its own post-quantum key, as its own login, with no ssh config read. Hosts on a never list, and WSL hosts for anyone but the admin, are refused. | drivers/rpc/nexus_rpc/broker_tools.py:942, :965; policy/ai_login.py:21 | different: app/broker/ssh_github.cpp:746 logs in as the AI's name through the broker agent, with no never list or admin-only list | 1.12 (partly) | no |
| a82f511e5 | B | Grok workers are given the project tools. A worker turn that did not end with end_turn is refused with its stop reason and the calls it ran, and is never counted as finished. | drivers/rpc/nexus_rpc/grok_batch.py:48, :810, :966 | absent: app/drivers/grok_batch.cpp:1041 counts any prompt result as Finished | needs a row | no |
| 6ee2ae5f3 | F | nexus_ssh finds policy/ai_login.py in an installed build (v1's Python packaging layout). | drivers/rpc/nexus_rpc/broker_tools.py | not applicable | — | no |
| 1cddd98de | B | A Grok worker has no deadline. A set limit is reported with its length, and an error with no text is named by its type. | drivers/rpc/nexus_rpc/grok_batch.py:46, :987, :1167 | present: app/drivers/grok_batch.h:355 leaves the timeout unset by default, and grok_batch.cpp:1263 names the limit | none needed | no |
| 8bab24bcf | T | Acceptance test of Grok children on the real binary. | drivers/rpc/grok_real_acceptance.py | — | — | no |
| b49725b23 | B | The Claude driver's hook refuses a pkill, killall, kill -1 or pattern kill that would hit the nexus server or anything it started, and names the pids. A driver ended by a signal nexus did not send is said so in the failure line and in who. | drivers/claude/src/nexus-kill.ts:167, :219; drivers/claude/src/wall.ts:986; src/server/supervisor.h:221; src/server/supervisor.cpp:1840 | absent: no kill rule in app/, and app/drivers/restart.cpp:41 says only "was ended by signal N" | needs a row | no |
| 6ae51a5ae | B | Tab switching runs once per press. Holding Command-Left/Right, Command-1 to 0, or Left/Right on a focused strip moves exactly one tab. The `repeating_keys` default is now empty. | src/view.cpp:1282-1290, :2245, :2276; policy/rules/client/window.star:1346; src/window_app.h; docs/ui-configuration.md | different: v2's legacy window.star:1344 and docs/ui-configuration.md:333 still repeat tab switching; the hand-drawn window is to be replaced | 4.3 and 4.7 (port from main) | yes |
| 99989672d | B | A served tool's bare name through use_tool ("project_shell") is let through. Grok fails it on its own and recovers, instead of a cancelled worker. | drivers/rpc/nexus_rpc/project_tools.py:62 | absent: app/drivers/grok_batch.cpp:927 needs the nexus_project__ prefix | needs a row | no |
| a6a3c4b83 | B | Every AI's environment, on every harness, walled or admin, has an empty credential.helper, GIT_TERMINAL_PROMPT=0 and askpass set to false, so git never asks the person's keychain. | drivers/rpc/nexus_rpc/git_grant.py:430 `no_keychain_env`; policy/nexus_policy.py; drivers/claude/src/env.ts:60; drivers/rpc/nexus_rpc/codex_account.py | different: app/wall/policy.cpp:353 strips GIT_ASKPASS and SSH_ASKPASS, and :1316 adds only core.hooksPath | needs a row | no |
| 09215b643 | B | The driver decides Muse approvals that Muse never sent a request for. It reads approval/listPending when Muse has been quiet for 20 s, or every 120 s while busy. A refused decide is said, and tried again. | drivers/rpc/nexus_rpc/driver.py:137-145, :360-365 `sweep` | absent: no listPending or approval/requested in app/ | 2.4 (partly) | no |
| 4a7f49823 | B | The admin AI's shell ssh, scp, sftp, rsync -e and git-over-ssh must give `-F /dev/null`, `-i <allowed key>` and IdentitiesOnly. Agent forwarding and -J are refused. | drivers/claude/src/ssh-identity.ts:45, :496; drivers/claude/src/wall.ts:987 | absent: no PreToolUse hook in app/ (v2's own nexus_ssh command line is safe, app/broker/ssh_github.cpp:767) | needs a row | no |
| 86902f63b | B | A fleet-admin AI can restart another AI with `nexus_bus_status restart <name>`. A turn quiet for 20 minutes with 2 or more delivered messages unanswered is shown as stalled, and each admin AI is told and woken. The limits are server_limits turn_stall_ms and turn_stall_messages. | src/server/drivers.cpp:3029 `adminRestart`, :3137 `watchStall`; src/server/turn_stall.h:38; src/sync/hub.cpp:5420 `setStalled`; src/sync/friend_notes.cpp:296; src/policy/limits.cpp:58; policy/rules/config.json:80-81; tools.json | absent: app/broker/mcp_server.cpp:104 offers who, pending and show; no stall watch, and no "stalled" kind in app/bus/presence.cpp:184 | 1.6 (restart); needs a row (stall) | no |
| 279cf3c1e | B | nexus_secrets exec reads a name the store lacks from the calling AI's own vault. | tools/secrets/store_exec.go:332 `readVault`, :349; tools/secrets/mcp.go | absent | 1.7 | no |
| 631d774b5 | T | Main CI fixes: fonts for window tests, lint, tests. | tests/window/fonts.conf and others | — | — | test only |
| 749a6e8f5 | T | Roadmap: the nexus_forgejo idea. | docs/roadmap.sexp | — | — | no |
| e6ded74b0 | B | A failed Codex turn says its status, error code, redacted message (cut at 200 characters) and last event. A cyber-policy refusal gets its own words. A closed RPC stream gives the exit status and stderr tail. The nexus_ssh jobs a return summary lists as unknown are asked of their machines first. | drivers/rpc/nexus_rpc/backends.py:1883 `codex_turn`, :1945; drivers/rpc/nexus_rpc/broker_tools.py:1717-1723 `reconcile_summary` | different: app/drivers/adapters.cpp:139 gives the code and message only; no job reconcile | needs a row | no |
| 836949580 | B | Children may run on any model at any effort, medium by default. For Claude, this goes in the startup text. For Codex, it is agents.default_subagent_reasoning_effort. For Grok, there are nexus-worker-<effort> types and an effort field per batch task. For Muse, there are room agents per model and effort. | drivers/rpc/nexus_rpc/worker_types.py:59; drivers/rpc/nexus_rpc/codex_account.py:130; drivers/claude/src/startup-text.ts:19; drivers/rpc/nexus_rpc/muse_account.py:52; drivers/rpc/nexus_rpc/grok_batch.py:116; drivers/rpc/nexus_rpc/child-choice.txt | absent: no child-choice text, no default_subagent_reasoning_effort, and no effort field in app/broker/batch_tool.h | needs a row | no |
| b7ceed2eb | B | A nexus_ssh job its machine has no record of is released. The sweep runs at each turn's start and end, and backs off between turns. | drivers/rpc/nexus_rpc/broker_tools.py:1647; drivers/claude/src/broker.ts | absent | 1.9 (partly) | no |
| 72e298024 | B | For an Antigravity pro child, /agents shows gemini-helium at xhigh until the transcript names the model. | drivers/rpc/nexus_rpc/backends.py:1438 | absent (no "helium" in app/) | 2.11 (partly) | no |
| 22b34c2c2 | B | When Codex refuses one turn but its harness is still up (busy, or with children), the harness and its children keep running. The recovery line says nexus ended none of them. | src/server/supervisor.cpp:2685, :2714 `recoveredWhy`; drivers/rpc/nexus_rpc/driver.py:1730, :2021, :2055 | not checked: v2's roadmap (t-v2-codex, doing) says the adapter keeps the direct children; I did not read that code | needs a row | no |
| 9aa0d3be4 | B | A message written to the driver but not yet taken in by the harness gets the receipt WRITTEN ("… has not read it"), not DELIVERED. A message for the next turn says how many messages are held. A turn holding 2 or more untaken messages for 20 minutes is stalled, even while it talks. | src/sync/hub.cpp:2264 `busDelivery`, :2317; src/sync/hub.h:708 `setHeldOf`; src/server/drivers.cpp:462; src/server/turn_stall.h | absent: app/bus/codec.cpp:417 has no written stage | 2.10 (partly) | no |
| bcdcbcf04 | B | A delayed friend-status note gives the children running now, and the earlier count with its time when they differ. | src/sync/friend_notes.cpp:394 `ready` | present: app/bus/presence.cpp:29 `live_line` | none needed | no |
| bb0874249 | B | nexus_bus_status is answered from the live session: the open turn, or the last one while idle. A background child can still use the board after its AI's turn ended. | src/server/drivers.cpp:2673-2676 (`takesBusSend`); drivers/claude/src/driver.ts | different: v2's bus refuses only a stopped sender (app/bus/scheduler.cpp:283), and the broker has no seat endpoint yet (row 1.3) | 1.6 | no |
| 076cbed36 | B | nexus_fleet takes `secrets`: named nova-secrets handed to the play, under the same rule as nexus_secrets exec. | tools/nova/record.go:44; tools/nova/args.go; tools.json | absent: app/broker/mcp_server.cpp:200 schema has action, args and timeoutSeconds | 1.5 (partly) | no |
| 605aae250 | B | A remote job's out file is capped, so a job that reads its own output cannot fill a disk. The cap is reported. | drivers/rpc/nexus_rpc/broker_tools.py:1241-1244 | absent | 1.12 (partly) | no |
| 7a71968ca | B | Packaged fleet plays move to nova-tools v2.0.152. security-check keeps push.conf when no push URL is given. ports.json gains four services. | tools/fleet/stage.py:15; tools/toolkit/assets | different: v2's tools/fleet/stage.py:15 is 082ba5ca77 (v2.0.123) | needs a row | no |
| 47f7583de | T | Rough-edges list. | docs | — | — | no |
| 680436fea | F | The sprint board's settled() stays false until the step that takes an offer has published (a test flake). | src/board.cpp:488, src/board.h:139 | not applicable until the window port | 4.3 (port from main) | yes |
| 891ecba74 | B | Walled AIs may read the Metal Toolchain cryptex mount, so `xcrun metal` works. | policy/rules/server/wall.star:42; drivers/claude/src/wall.ts:75; drivers/rpc/nexus_rpc/project_tools.py:133; tools/sandbox/profile.go:28 | absent: app/wall/policy.cpp:1330 has /System/Cryptexes but not /private/var/run/com.apple.security.cryptexd/mnt | needs a row | no |
| d978f002c | B | A Claude workflow counts as the agents it runs, in the child count and the pips. | drivers/claude/src/workflows.ts:1; drivers/claude/src/driver.ts | absent | 2.11 (partly) | no |
| d4e62d673 | B | For the root rule, an awk program or sed script (including --expression= and --file=) is text, not a path operand. False refusals stop, and a real `/` operand is still caught. | drivers/rpc/nexus_rpc/roots.py:19-55; drivers/claude/src/roots.ts; tools/nova/roots.go; tests/wall/root-commands.txt | absent: app/wall/policy.cpp:473 has the tokenizer but no awk or sed handling | needs a row | no |
| 8bd9b5b54 | T | Rough-edges list. | docs | — | — | no |
| b5f7bab6c | B | No AI shell login on hetzner-1 or crash. 1f4d53edf later reversed this for hetzner-1. | policy/ai_login.py | absent (no never list) | 1.12 (partly) | no |
| 52c3cf58c | B | Antigravity's renamed `nexus_project_<8 hex>` server is answered as nexus's own, so parallel calls are no longer cancelled. | drivers/rpc/nexus_rpc/project_tools.py:43 `SERVER_ALIAS`, :54 | absent: v2 accepts only the exact name (app/drivers/grok_batch.cpp:917) | 1.16 (partly) | no |
| 772c9ba61 | T | Version 1.0.77. | CMakeLists.txt | — | — | no |

### 1.0.78, 1.0.79, 1.0.80

| Change | Class | What changed | v1 carriers | v2 | Swap row | Window |
|---|---|---|---|---|---|---|
| b39265209 | B | A non-admin AI granted secrets exec runs its command under the server's wall. A grant can name single secrets (`secrets.exec-name.NAME`). | tools/capabilities/grants.go:68-72; tools/secrets/exec_wall.go:42; tools/secrets/mcp.go; tools.json | different: v2 refuses exec to every non-admin (app/vault/src/vault_seat.cpp:1183), a deliberate rule | 5.7 | no |
| f7da68f79 | T | Version 1.0.78. | — | — | — | no |
| 018b40f0d | B | The Antigravity room's MCP config is written just after the session opens, so nexus_project is listed once for the AI and its sub-agents. | drivers/rpc/nexus_rpc/antigravity_account.py:120-136; drivers/rpc/nexus_rpc/backends.py:2214 | different: app/drivers/wall_spec.cpp:645 writes it at room setup, and adapters.cpp:1926 also passes it in session/new. That is the 1.0.73 order that listed the tools twice | 1.16 (partly) | no |
| 8208ed488 | T | Version 1.0.79. | — | — | — | no |
| 1f4d53edf | B | hetzner-1 takes AI shell logins again, while crash stays refused. | policy/ai_login.py:21 | absent (no never list) | 1.12 (partly) | no |
| 6f6b54693 | T | Version 1.0.80. | — | — | — | no |

### After 1.0.80 (not yet released)

| Change | Class | What changed | v1 carriers | v2 | Swap row | Window |
|---|---|---|---|---|---|---|
| 71006c6cd | T | Roadmap: fleet child placement as a v2 area. | docs | — | — | no |
| e4d62886f | B | Muse's "host command admission capacity N is exhausted" (or overloaded) refusal of any call waits, from 0.25 s rising to 5 s, and is resent with a new commandId. It never ends the turn. Kept notifications are no longer capped at 4096. | drivers/rpc/nexus_rpc/driver.py:151-153, :291 `_MUSE_ADMISSION`, :295 `harness_busy`, :586, :610 `_call` | absent: no admission or overloaded handling in app/ | 2.13 (amend: v1 waits, it does not only say so) | no |
| 73f5e722b | B | Caps removed: 256 tasks per batch, 32 declarations per AI, 50 pending timers per AI, 50 open board notes per AI, and 4096 kept notifications for Grok wakes. The only limit left is 1,024 children. | src/sync/hub.cpp:6396; src/sync/notes.cpp; drivers/rpc/nexus_rpc/grok_batch.py:199; drivers/rpc/nexus_rpc/backends.py:2548 | different: the batch cap is gone (app/broker/batch_tool.h:11), but app/bus/types.h:23-24 still has 50 and 50, and app/jobs/jobs.h:489 still has 32 | 3.9 | no |
| ce84b33be | B | Claude login renewal reads Claude Code 2.1.353's token URL. The harness update finds the auth helper from the program's path, so an AI is no longer stuck on a Claude Code it cannot renew. | src/server/nexus-claude-auth:611-616; src/server/ai_check.h:51 `helperOfProgram`; src/server/server.cpp | absent: no renewal helper in app/; v2 hands the token by file descriptor (app/drivers/wall_spec.cpp:383) | 2.12 (update check); needs a row (renewal) | no |

## What I did not do

The clone was read only. I ran no tests or generators, so any statement above that a fixture is stale is based on matching strings, not on running the suite. Every "not checked" is named in its row. I did not read v2's Grok wake path, v2's Codex child handling on a refused turn, or the cases of the who, tab-address, stop, bus-lease and row-23 suites one by one.
