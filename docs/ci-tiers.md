# CI tiers

Every test has exactly one tier, and no test is ever skipped.

| Tier | Runs | Holds | Limit |
|---|---|---|---|
| `tier_pr` | every push to main and every pull request that changes anything outside v2's own trees (`.github/workflows/ci.yml`, on the fleet's own runners, label `nexus-pr`; [which pull requests](#a-pull-request-that-changes-only-v2s-trees)) | the fast unit tests, and one end-to-end happy path per feature | each job 2 minutes |
| `tier_nightly` | the nightly (`.github/workflows/nightly.yml`, from main) | every other test | none |

## How a test gets its tier

`cmake/tiers.cmake` adds the label `tier_pr` or `tier_nightly` to every test at the end of the configure:

- A test labelled `unit` is `tier_pr`.
- Any other test is `tier_nightly`.
- A row in `tests/tiers.txt` overrides the default for one test.

A row is `<test> <pr|nightly> <condition>`. The condition is the CMake options (joined with `+`) that are all on wherever the test is registered, or `ALWAYS`. The configure fails on any of these:

- a row whose condition holds but whose test does not exist;
- a malformed row;
- a second row for the same test;
- a test that already carries a tier label.

So a test the table names cannot quietly drop out of its tier. `.github/tiers-selftest.sh` checks all of this against planted cases (`tests/ci/tiers`) on every pull request.

A unit test stays per pull request only while it is fast. One that takes 1 s or more on a CI runner moves to the nightly, by a row in the table. It is never skipped.

## What a pull request builds

The per-pull-request build jobs (`macos`, `macos-link`, `linux` and `android`; `windows` and ios.yml's `ios-simulator` when run by hand) build `tier_pr_build` alone (the two macOS jobs each the share their tests run, below): the targets the `tier_pr` tests run, and nothing else. A change that relinks every program (the policy runtime's archive after a `policy/rules` edit, say) then relinks only those. The `linux-window` job builds `tier_pr_build_window`, the same for the `tier_pr` tests registered under `tests/window` alone, with the Linux window on (`-DNEXUS_WINDOW=ON`, Wayland and fontconfig), but for those that run the `nexus` program, and runs those tests. Beside it, `linux-window-program` builds `tier_pr_build_window_program`, the `nexus` program with the window (the whole server), and runs the window's `tier_pr` tests that start it, the screenshots from a state. `test-targets.txt` says which tests those are, so each of the window's tests runs in exactly one of the two. One job that built both went past its 2 minutes for a change to a header the server and the window share (#832). The `linux` job covers the rest of Linux. The nightly and cache-warm build everything. A new configuration's build directories are warmed before its first pull request run with `gh workflow run cache-warm.yml --ref <branch> -f only=<job>`.

`cmake/test_targets.cmake` wraps `add_test` and records each test's command line; at the end of the configure `cmake/tiers.cmake` makes `tier_pr_build` depend on, for each `tier_pr` test, the target its command names and every target an argument names with `$<TARGET_FILE:...>` (or `_FILE_DIR`, `_LINKER_FILE`, `_BUNDLE_DIR`). A program a test starts by a path of its own goes in the test's `NEXUS_NEEDS` property. The configure fails for a `tier_pr` test registered before the wrapper, or one whose command is a build-tree file that no target makes. A program the list still misses fails its test, never skips it (`.github/ctest.sh`). `.github/tiers-selftest.sh` checks both against planted cases.

## Who runs what

Per pull request that starts `ci.yml` (one that changes anything outside v2's own trees: the section below on such pull requests) and on every push to main, with `-L '^tier_pr$'` (the macOS jobs once the pull request is ready for review, not while it is a draft: "A draft pull request", below):

- `runners`: every workflow names fleet runners only; and the self-tests that need no nexus build.
- `macos` and `macos-link`: macOS Debug, in two parallel jobs that split the `tier_pr` tests between them (`NEXUS_MAC_LINK` in `ci.yml`, one regular expression: `macos-link` runs the tests that start the real server, `macos` every other test), each building only what its own tests run (`.github/build-tests.sh`, through `nexus-build`'s `selection`). One job that built a pull request's changes (66 to 94 s of cache misses on the Studio) and then ran the longest real-server test (41 to 46 s alone) went past its 2 minutes on PRs #775 and #781 and passed on the re-run, whose build directory already held the objects; the limit stays, and a test that long goes to the nightly by name in `tests/tiers.txt`, with its time.
- `linux`: Linux (nexus-server, the link, the window's logic), nexus's own code compiled at `-O0` with `NDEBUG` (`nexus-build`'s `linux-pr`, `NEXUS_OWN_OPTIMIZATION` in `CMakeLists.txt`; Prax keeps `-O3`), as `macos` compiles at `-O0`: a pull request that edits a widely included header recompiles about 90 translation units, and at `-O3` that build alone took 70 to 112 s of the job's 2 minutes (PR #885). The optimised build, with LTO, is the nightly's. Its build does not hold back for the machine's load (`nexus-build` `load-limit`): with Ninja's `-l`, a loaded runner ran its compiles one at a time and cut the job at 2 minutes. The self-tests that need no nexus build (the ctest wrapper's, the tiers' and the Tailscale cache prune's) run in `runners`, and the plain configure runs beside the build. For instructions for building the Wayland desktop client, see [Linux setup](setup.md#linux).
- `tailscale.yml`: the shim's unit tests, macOS and Linux.
- `server-policy` and `server-policy-rpc`: the Python tests, side by side: the policy host's (with the Go helpers' unit tests) and the rpc drivers'. `.github/python-tests.py` runs each test in its own worker process, one per core, and lists the slowest at the end.
- `python-macos`: the Python tests that need a real Mac and no vendor CLI (`.github/python-mac-tests.txt`).
- `claude-driver`: the Claude driver's own unit tests.
- `go-functional`: the Go helpers' tests on Linux: the toolkit's unit tests, and the functional tests (`-tags functional`) of the nova-tools runner, nexus_secrets on a real store and the sandbox's Linux wall. `.github/go-tests.sh` fails a failed, skipped or empty run. `go-functional-macos`: the sandbox's macOS wall.
- No job here starts TLC (Glenn, 2026-12-04: "There is no need to run TLC in each PR. We run them nightly only."). Every model check, the specs, their reversed witnesses and the code's trace checks (labels `model` and `model_nightly`, all `tier_nightly`), runs in the nightly's `model`, `model-large` and `model-window` jobs, below; core's (core/models) in `core-models-v2`.
- `schema-generated`: the checked-in generated code is what the schema pin makes.
- `roadmap`: `docs/roadmap.sexp` parses and renders into `docs/ROADMAP.md`'s marker pairs (the repository's own `tools/roadmap`, `render --dry-run`), and the page is committed with those pairs empty (`.github/roadmap-page-empty.sh`); each guard first refuses a planted failure (a roadmap missing its last parenthesis, a page with a table in it). The tables are not committed, so parallel roadmap edits never force a rebase: on a push to main, `roadmap-publish` renders them and force-pushes the page, on top of that commit, to the branch `roadmap`. `docs/roadmap.sexp` merges with git's union driver (`.gitattributes`), so rows added at the same place by two branches are both kept; a union that keeps two versions of one line (a key, row or cell twice, or a broken list) is refused by this job, and is resolved by hand.
- `tool-schemas`: every tool schema each driver lists, by every harness's rules (below).
- `ci-everywhere`: the run's verdict, every check above by name with its result in a per-check table (`.github/everywhere.py`, its planted cases in `.github/everywhere_test.py`). A timeout is never a failure: it is red only when a check finished on its own and was red (or the job's `NEEDS` is missing or unreadable). A check that did not finish is named by its true cause: timed out (with its limit), did not run (no runner, cancelled before start, skipped), cancelled, did not finish, or missing; "did not run" is never called a timeout. Any such check leaves the verdict not verified: its title carries the stable marker `<name> (not verified: 1 timed out at 2m, 2 did not run)`, its warnings and its summary name each check, and it is to be run again, never read as red and never as passed. It passes only when every check finished and passed. A check named in the job's `OPTIONAL` is listed as optional and does not decide it; none is. Two jobs carry it, since a job's title is fixed before it runs: `<name>-legs` judges and gives the marker, and `<name>`, the check merge tools read, takes its title from it. The merge tools refuse a not-verified check and run it again: nova-sprint's landing (its forge reads the marker as a stopped check, no verdict, and re-runs the run), app/edges' `merge_pr` (v2: CI not verified, merge refused). The repository has no branch protection or ruleset, so a merge by hand (GitHub's button, `gh pr merge`) is gated only by reading the title.

Each runner keeps main's build directories in `$RUNNER_WORKSPACE/v1-build/<name>` (`.github/actions/fleet-build`), apart from the branch `v2`'s `fleet-build/<name>` on the same runners: v2 builds another Prax pin with `NEXUS_V1_LEGACY=ON`, and when the two shared a directory a runner whose last job was the other line's rebuilt the whole tree, Prax's Slang shaders among them (ccache does not hold them; 52 s for one), and `linux-window` and `linux-window-program` were cut at 2 minutes (28 times in 61 pull-request runs before PR #1150's).

The v2 workflows (`core.yml`, `app*.yml`, `game*.yml`, `v2-unified.yml`) each end in an `-everywhere` check, e.g. `app-ui-kit-everywhere`: the run's verdict, every leg of its workflow by name with its result in a per-leg table (`.github/everywhere.py`, its planted cases in `.github/everywhere_test.py`). A timeout is never a failure: it is red only when a check finished on its own and was red (or the job's `NEEDS` is missing or unreadable). A leg that did not finish is named by its true cause: timed out (with its limit), did not run (no runner, cancelled before start, skipped), cancelled, did not finish, or missing; "did not run" is never called a timeout. Any such check leaves the verdict not verified: its title carries the stable marker `<name> (not verified: 1 timed out at 2m, 2 did not run)`, its warnings and its summary name each leg, and it is to be run again, never read as red and never as passed. It passes only when every leg finished and passed. A leg named in the job's `OPTIONAL` is listed as optional and does not decide it; none is. Two jobs carry it, since a job's title is fixed before it runs: `<name>-legs` judges and gives the marker, and `<name>`, the check merge tools read, takes its title from it. The merge tools refuse a not-verified check and run it again: nova-sprint's landing (its forge reads the marker as a stopped check, no verdict, and re-runs the run), app/edges' `merge_pr` (v2: CI not verified, merge refused). The repository has no branch protection or ruleset, so a merge by hand (GitHub's button, `gh pr merge`) is gated only by reading the title. A leg named in the job's `PUSH_ONLY` runs on push to v2 and on manual dispatch only (next section): on a pull request, skipped, it is listed as `not run on a pull request (runs on push to v2)` and decides nothing, and the summary names every such leg in one line; on push and dispatch it is required like any other. A job stopped by the fleet's 2-minute rule is timed out (not verified), never red, even though its post steps (`Post Run actions/checkout`) and the fleet's job-completed hook (`Complete runner`) fail as it is stopped: only a step red before the first cancelled step makes a stopped job red. A check where no required leg passed (every leg `PUSH_ONLY` and skipped, say) is never passed: it is not verified, marker `no required leg passed`.

## Which legs run on a pull request (v2)

The fleet has two Windows runners (captain) and two macOS runners for pull requests (both on mini-m5; three until 2026-12-22, when the third was found only to wait for one of the machine's two build slots), against the 93 Linux, 25 macOS and 20 Windows jobs a v2 pull request head started until 2026-12-22 (9 macOS and 2 Windows since then, and 4 macOS for a pull request that changes only v2's trees: the next section). Measured on 2026-12-22 (23 heads in 74 minutes), macOS legs waited a median 16 minutes and Windows legs 20 to 35, demand was 1.5 times what the macOS runners can do and 3.4 times the Windows runners', and a pull request pushed again within 20 minutes never got a Windows verdict. Windows is parked as a product platform (below); the kernel, `core/`, must still compile everywhere. So:

- **On every pull request:** every Linux leg; `core`'s every leg (Linux, cross, `macos`, `ios`, `windows-msvc` and `windows-clang-cl`), so core compiles on every platform on every pull request; `app (macos)`; `v2-unified (macos-arm64)`, which builds the whole unified stack, Nexus.app among it, with AppleClang and runs the macOS-only and desktop-path tests (below, "What v2-unified runs"), so the stack still compiles and runs on macOS; and every job of `ci.yml`, unless the pull request changes only v2's own trees (the section below). The macOS and Windows legs among these run once the pull request is ready for review, not while it is a draft ("A draft pull request", below).
- **On push to v2 and on manual dispatch only:** the 18 app-level Windows legs (`windows-msvc` and `windows-clang-cl` of `app`, `app-bus`, `app-drivers`, `app-store`, `app-sync`, `app-ui-kit`, `app-vault`, `app-window` and `game-views`), and the 16 macOS legs of the app layers and games (`app-bus`, `app-cutover`, `app-drivers`, `app-edges`, `app-migration`, `app-security`, `app-starlark`, `app-store`, `app-sync`, `app-ui-kit`, `app-vault`, `app-window`, `game`, `game-fleet`, `game-sprint`, `game-views`). Each has `if: github.event_name == 'push' || github.event_name == 'workflow_dispatch'` and a job-level concurrency group of its own per leg and branch, cancel-in-progress on push only: when merges land close together only the newest v2 head's legs run, and an older head's leg, cancelled, reads as not verified, never red, and is named superseded: "superseded; re-run only the newest v2 head". Re-running an older head's cancelled legs would enter the same group and cancel the newest head's, so only the newest v2 head is re-run. The workflow-level groups are one per commit on push and never cancel, so the two do not meet.

What a pull request no longer proves, and where it is proved: an app layer's or game's own unit tests on macOS, the x86_64 slice those legs build, and an app layer's or game-views' Windows build and tests are first run on the push to v2 that merges it. A break there shows on v2's push run against that merge only when no later merge supersedes it: when merges land close together, that merge's legs are cancelled and the break first shows on a later v2 head's run, against several merges at once. To prove them before merging, run the workflow by hand on the branch (`gh workflow run app-store.yml --ref <branch>`), which runs every leg.

## Which areas a pull request starts (v2)

Each per-area workflow (`core`, `app`, the twelve `app-*` and the four `game*`) starts with one small job, `<area>-everywhere-paths`, which asks `.github/area-changed.py <area>` whether the pull request changes a path the area builds from. It takes the files the run's merge commit changes against its first parent, v2's head (`git diff --no-renames`, so a renamed file's old name counts; the job checks out with `fetch-depth: 2`), or, should the checkout not be that merge commit, the pull request's file list from GitHub's API, and matches them against the area's list in `.github/areas.txt`. When one matches, the legs run as before. When none does, every leg is skipped, and the verdict still runs and passes with one plain line: `no leg needed on this pull request; not run on this pull request, as it changes no path the area builds from (none of the 3 changed files is a path app-store builds from (.github/areas.txt): ...)`, each leg listed in its table as `not run: this pull request changes no path the area builds from`. So every area's verdict check is reported on every pull request, which the required checks of roadmap row 0.3 need: a workflow filtered by `on.pull_request.paths` would report no check at all, and a required check that never reports blocks the merge.

Only a skip is excused. A leg that ran is judged as always, and the excuse holds only when the paths job said `run=false` on a `pull_request` event. On push and dispatch the paths job always says run. It fails open: an unreadable file list, a pull request at the API's cap of 3000 files (when the API is the source), or an area missing from `areas.txt` all run the area. A paths job that fails outright leaves the legs running (their `if:` is `needs.<area>-everywhere-paths.outputs.run != 'false'`) and the verdict red.

On a draft the area's paths come first: when a draft changes no path of the area, every skipped leg, the macOS and Windows ones the draft would skip anyway among them, reads `not run: this pull request changes no path the area builds from` and the check passes, never `not verified: draft`. When it does change one, the draft rule below holds as for any draft. The macOS and Windows legs' `if:` carries both conditions: `!cancelled() && needs.<area>-everywhere-paths.outputs.run != 'false' && (github.event_name != 'pull_request' || github.event.pull_request.draft == false)`.

How each area's list was made, never from its name (the file's header says the same):

- Areas whose jobs check out sparsely (`app`, `app-bus`, `app-drivers`, `app-edges`, `app-migration`, `app-security`, `app-store`, `app-sync`, `app-vault`, `app-window`, `core`): the checkout's own list. Their build and tests cannot read anything else or they would fail, so the list is a proven upper bound.
- Areas whose Linux and macOS jobs check out the whole tree (`app-cutover`, `app-starlark`, `app-ui-kit`, `game`, `game-fleet`, `game-sprint`, `game-views`): every path inside the checkout that their Linux legs (each compiler, build and tests, fresh build directories) named in a file call under `strace -f` on vision on 2026-12-22, found or not. Each path is reduced to its directory (`app/<layer>/**`, `scripts/<area>/**`, a top-level directory's `**`), and a file the build looked for and did not find is listed too (`absent` lines: cargo's search for `.cargo/config.toml` and a workspace `Cargo.toml`; the include directory `scripts/` of `game`). The tree-wide `touch` of `.github/source-times.sh` and git's own reads are left out, and so is a directory only stat'ed on the way to a file in it. Their macOS legs run the same `cmake -S`, and `game-views`' Windows leg checks out a subset.
- Every area: the files at the top of `.github/` and its actions (any change there runs every area, this script and its list among them), `.gitattributes`, and the area's own workflow file. Another area's workflow file does not start it.
- Include directories that are not an area's own: the repository's root is one for `app/cutover`'s end-to-end test and `app/application`'s bridge, and `app/` for both, searched before the system's. A file added there under the name of a system header those builds include would be compiled in its place, so `app-cutover` (and `app`, whose sparse checkout has the root's files) lists those names as `absent` lines (`root-includes`, `app-includes`: every system header the two builds include, by its first path component, from `ninja -t deps`).

The traced lists are guarded. A trace under ccache misses headers: a hit restores the object and its dependency list without the compiler opening them (`app-cutover`'s trace had no `app/common`, which its objects include). So each traced area's Linux legs, after their build, run `python3 -I .github/area-inputs.py <area> "$NEXUS_BUILD"`. It reads what the build itself records as read: `ninja -t deps` (each object's source and headers), `ninja -t inputs all` (custom commands' inputs), CMake's own inputs (`ninja -t query build.ninja`), and cargo's dep-info files under `$NEXUS_CARGO_TARGET_DIR`. It fails, naming the file, for any tracked file of the checkout among them that the area's list does not cover, and it fails when it found none. Files a test reads at run time are outside what it sees; for those the trace stands. Its planted cases run in `ci.yml`'s `runners` job (`--selftest`).

When in doubt a path is in. A layer that starts to read another changes its own files, so the pull request that adds the read runs the area; a later pull request that changes only the other layer runs it only if the list says so. For a sparse area that list is the checkout, so the first pull request with the new read fails until both lists name the layer. For a full-checkout area, the guard above fails that pull request's Linux leg by name until `areas.txt` lists it. Should one be missed, `v2-unified`'s Linux legs, which build and test the whole unified stack on every pull request, still run every test, and the push to v2 runs every area.

`ci.yml`'s `runners` job runs `python3 -I .github/area-changed.py --selftest`. It checks the answer for planted changed files (`tests/ci/area-paths/cases.txt`: each kind of path above, renames, and the fail-open answers), and the list's lint. The lint fails a pattern that names no tracked file unless it is an `absent` line, an area whose own workflow is not among its paths, and a workflow that asks for an area `areas.txt` does not have. It fails when it read no planted case, and it refuses a planted typo. The cost is one extra small job per area for each pull request head, on a Linux runner (a sparse checkout of `.github` and one API call, a few seconds). On #2180, which changed `app/engine` and `app/CMakeLists.txt`, the areas whose legs would have started are `app` and `app-cutover`, 6 legs where 44 started (`core`'s two Windows and two Apple legs among those not started); `v2-unified` and `v2-parity` are not per-area workflows and run as before.

## A draft pull request

A push to a draft pull request starts the Linux legs only. The macOS and Windows legs a pull request runs start when it is marked ready for review, and on every push to it while it is ready. Why: on 2026-12-22 about 55 pull requests against v2 were about to open, and two macOS and two Windows runners cannot serve a leg on every push of every draft; a draft is work in progress that nobody merges (GitHub refuses to), so its pushes get the Linux answer in minutes and the two scarce platforms serve the pull requests that are up for review.

| | Linux legs | macOS and Windows legs a pull request runs | `PUSH_ONLY` legs (above) |
|---|---|---|---|
| push to a draft (and opening or reopening one) | run | skipped | skipped |
| marked ready for review | run again, on the same head | run | skipped |
| push while ready (and opening or reopening it ready) | run | run | skipped |
| push to v2 or main, dispatch, the nightly | as before | as before | as before |

The legs that wait for ready are the ones the section above lists as run on every pull request: `core (macos)`, `core (ios)`, `core (windows-msvc)` and `core (windows-clang-cl)`; `app (macos)`; `v2-unified (macos-arm64)`; and, when the pull request starts `ci.yml` (the next section), its `macos`, `macos-link`, `python-macos` and `go-functional-macos` and `tailscale.yml`'s `tailscale-macos`: 9 macOS and 2 Windows jobs, or 4 and 2 for a pull request that changes only v2's trees. Nothing else changes: the same tests, runners and limits, and the `PUSH_ONLY` legs still run on push to v2 and on dispatch only.

How it is built:

- Each of those jobs has `if: github.event_name != 'pull_request' || github.event.pull_request.draft == false` (`v2-unified`'s macOS leg beside its `!inputs.prime`), so pushes, dispatches and schedules are as before. `tailscale-macos` carries it inside `tailscale.yml`: in a called workflow `github.event` is the caller's, and `ci.yml`'s `tailscale` job still runs `tailscale-linux` on a draft.
- `core.yml`, `app.yml`, `v2-unified.yml` and `ci.yml` list `ready_for_review` among their `pull_request` types beside the three defaults (`opened`, `synchronize`, `reopened`): GitHub starts no run for "ready for review" by default. The other v2 workflows (`app-*.yml`, `game*.yml`, `v2-parity.yml`) do not: their macOS and Windows legs never run on a pull request, so a run of theirs at "ready for review" would only repeat the Linux legs of an unchanged head.
- The run "ready for review" starts is a whole run on the same head: the Linux legs run again beside the macOS and Windows ones, so one run's verdict covers every leg.

The verdict (`.github/everywhere.py`): a workflow's `-everywhere-legs` job names those legs in `READY_ONLY` and passes `DRAFT` (`github.event.pull_request.draft`). On a draft each such leg, skipped, is listed as `not run on a draft (runs when ready for review)`, and the check is not verified with the marker `draft`: `core-everywhere (not verified: draft)`. It is never passed, since those legs checked nothing, and never red on their account; its line says the legs that ran finished green. A red Linux leg beside them is red. A Linux leg cut at its limit beside them gives `(not verified: draft, 1 timed out at 2m)`. Only that skip is called draft: a `READY_ONLY` leg skipped on a ready pull request, on push or on dispatch is `did not run (skipped)`, and so is a leg `READY_ONLY` does not name that was skipped on a draft; a needed job it does not name, skipped, gets a row of its own. A matrix job skipped by its `if:` is one job named by its unfilled template, and `core`'s and `app`'s macOS matrix shares its template with the Linux one, so the item `core ($*)=core (macos and ios)` shows it by what it would have run. The workflows whose macOS and Windows legs are all `PUSH_ONLY` read on a draft as on any pull request: passed, with those legs named as not run on a pull request.

A draft's not-verified check is not "to be run again": a re-run reads the event that started the run, in which the pull request is still a draft, and skips the legs again. Mark the pull request ready for review. A draft's head also has no `tailscale-macos` commit status; a missing status is not a pass.

Concurrency. Each workflow has one group per pull request number, and a newer run of the group cancels the older one, queued or running. "Ready for review" is one more event in that group, so in each order:

- **Push to a draft, then ready.** If the push's run is still going, the ready run cancels it and runs every leg on the same head; the cancelled run was the Linux legs alone, on that head, and the ready run runs them again. If it had finished, nothing is cancelled.
- **Ready, then push.** The push's run cancels the ready run if it is still going, and, the pull request being ready, runs every leg on the new head. The old head's macOS and Windows legs are cancelled, which is right: nobody merges that head.
- **Push and ready within seconds of each other.** Each event's run reads the pull request as it was at that event, and the group keeps the run created last. Push then ready: the ready run (new head, every leg) wins. Ready then push: the push's run (new head, ready, every leg) wins. Should GitHub create the two runs in the other order than the events happened, the head is left with a draft's run though the pull request is ready: its verdict says `not verified: draft`, never passed, and the next push, or converting to draft and marking ready again, or `gh workflow run <workflow> --ref <branch>`, runs every leg.
- **Converted back to a draft.** No run starts and none is cancelled: the legs of the ready run still going finish. The next push is a draft's.

A pull request that changes only v2's trees starts none of `ci.yml` when it is marked ready either: `paths-ignore` holds for that event as for a push.

## A pull request that changes only v2's trees

`ci.yml` builds and checks the v1 tree (`NEXUS_V1_LEGACY=ON`). A pull request that changes nothing outside `app/`, `core/`, `scripts/`, `tests/behaviour/` and `tests/fixtures/v1-parity/` starts none of it (`on.pull_request.paths-ignore` in `ci.yml`): the v1 tree's builds and tests read nothing under those directories, so such a pull request cannot change a result there, and its own tests run in the v2 workflows (`core.yml`, `app*.yml`, `game*.yml`, `v2-unified.yml`). A pull request that changes any other file (a v1 source, `CMakeLists.txt`, `cmake/`, `docs/`, `.github/`, any other test) runs all of `ci.yml` as before, and so does every push to main and every run by hand.

Why: until 2026-12-22 every v2 pull request head started 9 macOS jobs (`core (macos)`, `core (ios)`, `app (macos)`, `v2-unified (macos-arm64)` and `ci.yml`'s `macos`, `macos-link`, `python-macos`, `go-functional-macos` and `tailscale-macos`), on a fleet with two macOS runners for pull requests. That morning a head's macOS legs waited over half an hour (#2166: `v2-unified (macos-arm64)` was created at 10:23Z and started at 11:15Z), and no v2 pull request merges before its macOS legs. A v2-only pull request now starts 4 macOS jobs, and none of `ci.yml`'s Linux jobs.

What holds the claim up, and what does not:

- Each job of `ci.yml` that checks out the tree to build, test or check it removes exactly the listed directories from its checkout (`.github/v1-alone.sh`, step "Without v2's trees"; after the build-directory step where a job has one, since that step sets the time of every tracked file). `runners` does the same after the one self-test that needs the directories. So a v1 read of one of them that fails when it is absent is red on the pull request that introduces it: that pull request changes a v1 file and so starts `ci.yml`. There is one list: the script reads it from the workflow, takes only items of the form `DIR/**`, and refuses anything else (a file pattern, `.github`, a path that climbs out, a directory the checkout does not have or that is a link, an empty list). Its planted cases are `tests/ci/v1-alone`.
- A read that tolerates absence (a glob, a walk, an if-exists) is not caught that way. It is found by reading, and one exists: the display-guard scan (`tests/window/display_guard_scan.cmake`, the test `window_unit_display_guard_scan`) walks every test file under `tests/`. So `v2-unified.yml`'s Linux job runs that scan over the whole tree on every pull request, and `tests/behaviour` and `tests/fixtures/v1-parity` stay covered.
- `tailscale-macos` and `tailscale-linux` (called from `ci.yml`) remove nothing: they check out the head themselves and build `src/tailscale` alone. That they read none of the listed directories is by reading only.

Known limits:

- GitHub reads at most 300 changed files for a path filter. A pull request that changes more than 300 files, with every one of the first 300 under the listed directories and a v1 file after them, is skipped though it should run, and nothing says so. Run it by hand: `gh workflow run ci.yml --ref <branch>`.
- A v2-only pull request has no `ci-everywhere` check and no `tailscale-macos` or `tailscale-linux` commit status. Nothing in the repository requires them by name today. A merge tool that does must treat their absence on such a pull request as "not needed", or `ci.yml` must start on every pull request and skip its legs inside the run, with a verdict that says so; that is the form this takes when the checks become required (roadmap row 0.3).
- A run that is no longer needed is not cancelled: when a head that changed a v1 file is followed by a head that changes only v2's trees, no new `ci.yml` run replaces the old one, so the old head's jobs still run. `cancel-stale` handles closed pull requests and pushes to v2 only.
- `ci.yml` does not run on pushes to v2. After v2-only merges, the v1 jobs on v2's head are run by hand (`gh workflow run ci.yml --ref v2`) until the nightly does it (roadmap row 0.2).

## The large runners

`v2-unified`'s two Linux legs, `v2-unified (linux-gcc)` and `v2-unified (linux-clang)`, and no other leg, ask for the label `nexus-pr-large` beside `nexus-pr`. They build the whole unified stack and run its tests: on amd-1 (8 cores, 16 threads) the build took 45 s and the tests 68 s or more, and 3 of 6 runs there were cut at the 2-minute limit (2026-12-22), while hetzner-2 and hetzner-3 passed the old named list in 26 to 73 s. Since #2166 the legs run every test not labelled `nightly` (below): 53 to 62 s on hetzner-3 in #2166's run, about 40 to 50 s warm with no source change, and 78 to 160 s on a build directory's first run (cold). `v2-unified (engine-grant models)` stays on the ordinary runners: it builds one target and runs in about 30 s.

Today (2026-12-22) the runners that take these legs are hetzner-2-1, hetzner-2-2, hetzner-3-1 and hetzner-3-2, which carry `nexus-pr` and `nexus-pr-large`. Vision's eight runners carry `nexus-pr-large` too, but not `nexus-pr`: vision is out of the pull-request pool until per-commit jobs size themselves to a share of the machine (with eight runners each building on all 64 threads from cold directories it reached a load of 211), so these legs do not land there.

A runner new to these legs is cold for them: its `v2-unified-<compiler>` build and cargo target directories have never been built. A cold leg is cut at 2 minutes in its build: both legs of #2164's first run were, on vision-5 and vision-6. `cache-warm.yml` does not warm these directories. Before a runner takes these legs, warm it with the very same job (the same build directory, configure and targets, both compilers) on that runner alone, with no time limit: `gh workflow run v2-unified.yml --ref v2 -f prime=true -f runner=<runner name>`, one run per runner, one runner at a time on a shared machine. The macOS leg, the models job and the verdict jobs do not run in it. A prime's own tests can time out when the machine is loaded; its build directory is warm once its build step has passed the build, whatever its tests say.

## What v2-unified runs

`v2-unified`'s Linux legs configure the unified build (`cmake -S .`: core, app and scripts together, the unified engine on), build everything it defines, and run every test it registers that is not labelled `nightly` (`ctest -LE '^nightly$'`, no name list). The macOS leg and the models job configure the same tree, but the Linux legs are the only pull-request jobs that run all of its tests. The `app*.yml` jobs build `app/` alone with the unified engine off, where a test such as `app_ui_tool_test` compiles without its Starlark half and passes in 0.00 s: until 2026-12-22 its Starlark tests ran in no pull-request job (#2143), because v2-unified ran a fixed list of names.

After the tests, `.github/unified-tests.py check` reads what the build registers (`ctest --show-only=json-v1`) and what ran (ctest's `--output-junit` file). It fails the leg, by name, for any registered test not labelled `nightly` that did not run (absent, disabled or not run), and when the build registers none. `.github/unified-tests.txt` holds two more rules: the only tests that may carry the label `nightly`, by name (nine on 2026-12-22; any other test so labelled fails the guard, so taking a test out of the pull request is a visible change to that file), and a floor on the number of tests not labelled `nightly` the build registers (344; the guard compares the build with itself and cannot see a test the configure left out, so below the floor fails; raising it is one line). Both configures pass `-U '*_TESTS'`, so every layer's tests option takes its default even when an earlier configure in that persistent build directory cached it OFF. Its planted cases (`tests/ci/unified-tests`) run in `ci.yml`'s `runners` job.

When your change rebuilds most of the tree, a leg can be cut at its 2 minutes: it then reads "not verified", not red. Run the cut leg again: the objects it finished are in its build directory and the machine's ccache, so each run gets further and it converges. Or warm the branch first with `gh workflow run v2-unified.yml --ref <branch> -f prime=true -f runner=<name>` on the large runners ("The large runners" above). A build directory's first run is the slowest: ctest has no cost data there yet, so it starts its longest test (`app_wall_dst`, 25 to 38 s, single-threaded) about 230th rather than first.

The macOS leg cannot run them all in its 2 minutes: on #2166's run it finished 87 of the Mac's 326 in its first 58 s of tests, each desktop end-to-end test taking 20 to 36 s there. So it runs a named list, stated in the workflow as what the Mac adds over Linux: the whole unified build with AppleClang and the macOS SDK (`all`, and Nexus.app); every macOS-only test, by name prefix (`macos_*`, Nexus.app's client, and core's `core_apple_*` and `core_macos_*`), so a new one runs without an edit; and the engine's desktop-path tests on macOS's own processes, sockets and files. `macos_nexus_app_text_client` ran in no pull-request job before #2166. The guard covers the Linux build; a macOS-only test whose name does not start with one of those prefixes would run in no pull-request job.

To see that your test ran: in a v2-unified leg's log, the build step lists every registered test as `unified-test	pr	<name>	<labels>` (`nightly` in place of `pr` for the nightly's), and ctest's line `Test #N: <name> .....   Passed` is the proof it ran.

## Each job's share of a machine

A runner shares its machine with the other runners there, of nexus and of other repositories. The registry gives every repository's jobs on a machine a share, `NOVA_JOB_CORES` (2 on amd, hetzner, hulk and intel; 4 on vision and captain), and `.github/job-cores.sh` with no argument reads it (ci.yml's claude-driver, tailscale.yml, models.yml and the nightly). A v2 leg cannot build in its 2 minutes on 2 cores, so the v2 jobs' build environment (`.github/v2-build-env.sh`, the `fleet-build` and `hosted-caches` actions) reads nexus's own share instead, `NEXUS_JOB_CORES`, through `job-cores.sh nexus` (compile jobs: `JOBS`, `CARGO_BUILD_JOBS`) and `job-cores.sh nexus-tests` (`TEST_JOBS`):

- **Unset, empty or not a positive integer:** the core count, for both, as before. That is the case on amd and hetzner today, so nothing changes there.
- **Set (vision: 8 of 64 threads, for its eight runners):** that many compile jobs, and four times that many test jobs, each capped at the core count.

Tests get four times the share because they are light and many wait on I/O and timers. Measured on vision on 2026-12-22, with v2-unified's 345 tests warm and ctest's cost data present: -j8 took 116 s, -j16 65-67 s, -j32 39 s and -j64 32 s, against about 30 s for the longest test (`app_wall_dst`) alone. At -j32 the machine's load rose by about 6. Every job's log says which share it used (`NEXUS_JOB_CORES on <host> is 8: nexus's nexus uses 8 (of 64 cores)`). The registry sets `NEXUS_JOB_CORES` in the machine's `runner_env`, and the github-runners play writes it into each runner's unit.

## Tool schemas

A harness that refuses one tool schema refuses the AI's whole toolbox, and the AI cannot run at all: on 2026-12-01
Antigravity refused nexus_sprint's `action` pattern, whose lookahead Go's regexp (RE2) does not have, and Emma could
not take a turn ("building toolbox: tool mcp_nexus_project_nexus_sprint advertises an invalid parameter schema"). So
every pull request runs `.github/tool-schemas.sh` (the `tool-schemas` job), which dumps every tool each driver lists
with every binding on: the rpc driver's (`drivers/rpc/tool_schemas.py dump`: `project_tools.listed_tools`, with the
native bus send and with the legacy one, and the bus tool's own server, `bus_tool.respond`), shown to Codex, Grok,
Muse and Antigravity; and the Claude driver's MCP server (`drivers/claude/test/dump-tools.ts`), shown to Claude. Each
schema must pass:

- `tools/schemacheck` (Go): the JSON Schema 2020-12 metaschema; the Go MCP SDK's own schema package
  (`github.com/google/jsonschema-go`, read and resolved, as a Go harness does); every `pattern` and
  `patternProperties` key under Go's `regexp`, which is RE2 (no lookaround, backreference, atomic group or possessive
  quantifier); a top-level `"type": "object"`; every `required` name among the properties; a name of 1 to 46
  letters, digits, `_` or `-` (Antigravity shows `mcp_nexus_project_<name>`, at most 64); no name twice in a listing;
  and only the keywords in `portable` in `tools/schemacheck/check.go`. That subset is the keywords the drivers listed
  while all five harnesses ran: none of them documents what it takes, so a keyword new to the list is tried on each
  harness shown it before it is added. `$schema` and `propertyNames`, which the Claude Agent SDK writes, are allowed
  in Claude's schemas alone.
- `tools/schemacheck/ecma.mjs`: every pattern as an ECMAScript regular expression with the `u` flag.
- `drivers/rpc/tool_schemas.py patterns`: every pattern under Python's `re`.

`--selftest` first plants, in a copy of the rpc dump, a pattern only one engine refuses (the lookahead of 2026-11-30,
a Python named group, a `\p` class), and each check must refuse its own.

## The harness smoke

A schema can be valid and the toolbox still not build: a binding that lists nothing, a server that does not answer,
a tool the harness refuses for a reason the schema check does not know. So every pull request also starts each
driver against an offline fake of its harness and requires the harness's toolbox to build from the driver's own MCP
server, with every binding on, and a turn to be answered:

- `drivers/rpc/test_harness_smoke.py` (the `server-policy-rpc` job): Codex, Antigravity, Grok and Muse, each the real rpc
  driver over `fake_harness.py`, which at session open asks the driver's socket `initialize` and `tools/list`, as the
  harness does, and refuses the toolbox as the harness does (arguments that are not an object; for Antigravity a
  pattern Go's regexp lacks), ending the session with Antigravity's own error. Its reversed witness plants the
  pattern of 2026-11-30 in `nexus_sprint`: Antigravity's turn must not run, Codex's must.
- `drivers/claude/test/unit/smoke.test.ts` (the `claude-driver` job): the Claude driver started over its fake
  harness, and the MCP server made from the start it hands the harness (`nexusMcpServer`, the one `main.ts` gives
  Claude) listing every tool over an in-memory transport.

What no smoke has yet: a recording of each real harness's own `tools/list` exchange and toolbox check. The fakes
refuse what is known to be refused (Antigravity's RE2, 2026-12-01); the rest of what Codex, Grok, Muse, Antigravity
and Claude Code check when they build a toolbox is not recorded in the repository, and each of their CLIs needs a
signed-in account to start a session, so no job runs them per pull request. The install's canary (docs/builds.md,
"The canary") runs the new build's drivers, with a `tools` check step, on the machine itself after the handover and
before the target is kept, and rolls back to the build before when an AI that was ready is not.

By hand only while parked (below): `windows` (Windows), `ios.yml`'s `ios-device` and `ios-simulator`, and

- `watch`: the Apple Watch core's unit tests (the still-frames test among them) from the watch's own build (`cmake -S watch`, where every test is a fast unit test, so it selects `-L unit`), and the watchOS app compiled for the simulator and a watch (docs/watch.md). nexus's own build leaves the watch out of its default targets; the nightly builds its walks and speech tools by name.

Nightly (`nightly.yml`), with `-L '^tier_nightly$'`:

- `mock-first-run` runs the [Mock provider first run](mock.md#nightly-first-run) with a fresh home and saves the two offscreen screenshots on Linux and macOS. Windows is parked.
- `macos-debug`, `linux-nightly` and `windows-nightly`: the same configurations. They leave out the model checks, the Claude driver's conformance and the tests that time the real clock, which have their own jobs:
  - the `model*` jobs: `model`, every shard of `.github/model-shards.txt` (label `model`) with no time limit; `model-large`, the largest instances (label `model_nightly`); `model-window`, the tab-label and account-picker traces, whose walks need the window's logic, on macOS; `core-models-v2`, nexus 2 core's checks (core/models), checked out from the v2 branch, since a schedule fires only from main;
  - `claude-driver-macos` and `claude-driver-linux`;
  - `frame-budget`, `macos-release` and `server-lock`;
  - `watch-speech`: the watch's speech test, on the fleet Mac.
  - `agents-soak`: the agents soak (label `soak`, tests/link/agents_soak.cpp), 45 minutes of five AIs on the real server
    checked against the state cursor's rules, and its reversed witness, on Linux.
- `linux-window-release`: the Linux window (Wayland) at -O3 with ThinLTO (nexus's own code at -O3, Prax's libraries with ThinLTO), in a build directory of its own: every tier_pr and tier_nightly test registered under tests/window but the frame budget's two real-clock tests (`frame-budget`'s). ci.yml's `linux-window` and `linux-window-program` build that code at -O0 to fit their 2 minutes, so this keeps it built and tested optimised on Linux.
- `linux-from-source`: the Linux path of docs/setup.md as a newcomer follows it, in a fresh `ubuntu:24.04` container (rootless podman on the runner), nothing cached: the page's own step 1 and 2 commands, read out of the page, then setup and `SERVING` (`.github/from-source-linux.sh`). nexus is never shipped built, so the page is the install, and this job fails when the page does.
- `windows-from-source`: the window's build of docs/windows.md as a newcomer runs it, on captain's Windows side: a fresh clone of the commit into a new directory, nothing cached, the page's configure (`-A x64`) and build (`--config Release`, LTO on) and its unit tests (`ctest -C Release -L unit`). Nightly only: Windows per pull request stays parked (below).
- The nightly also runs configurations a pull request does not build: the Release build with LTO, the sanitizers, WSL2, the token walls, and the Tailscale shim's functional tests and Windows build.
- `python-native`: the Python tests that need a vendor's CLI on a real Mac (`.github/python-vendor-tests.txt`), on the fleet Mac; the ones that need agy, grok or Muse run in no job, as no CI machine carries those harnesses (`.github/python-no-runner-tests.txt`); the ones that need a Mac and no CLI (`.github/python-mac-tests.txt`) run on every pull request in `python-macos`. `.github/python-tests.py` holds them to the same rule as ctest: a skip fails the run.
- By hand, the nightly runs every job, or only the ones its `only` input names: `gh workflow run nightly.yml --ref main -f only=python-native` proves a fix to one job without starting the rest.

Every ctest call goes through `.github/ctest.sh` (`ctest.ps1` on Windows). It fails a skipped or disabled test and a selection of no tests.

## Always supported: the macOS app and the Linux server

This is a permanent rule (Glenn, 2026-11-30: "Yes, we must always support macos and linux server."). The macOS app and the Linux server are always supported, and their jobs (`macos`, `linux`, `tailscale.yml`'s macOS and Linux, `server-policy`, `claude-driver`, `schema-generated`, `runners`) always run on every pull request and every push to main. They are never parked, moved to the nightly or run by hand only. The macOS ones run on a pull request from the moment it is ready for review, and on every push after that ("A draft pull request", above): a draft cannot merge, and a draft's verdict is never read as passed.

## Parked platforms: Windows, iOS and watch

Glenn, 2026-11-30: "Please punt on all platforms for the moment. We focus on releasing first with MacOS only." Only Windows, iOS and watch are parked:

- `windows.yml`, `watch.yml` and `ios.yml` (`ios-device`, `ios-simulator`) run by hand only (`gh workflow run windows.yml --ref <branch>`, and the same for the others), never per pull request or on a push to main. Each is a workflow of its own, so no pull request shows a skipped job. `windows.yml` and `watch.yml` were `ci.yml` jobs that ran only on `workflow_dispatch`, and every pull request showed them skipped (2026-12-03). Windows also waits on its warm build fitting 2 minutes: on captain, MSBuild compiles Prax's Slang shaders again on every build, past the 2 minutes (roadmap `windows-per-pr`).
- `cache-warm.yml`'s `windows`, `ios` and `watch` jobs run by hand only too, so a push to main warms only the macOS and Linux directories.
- `nightly.yml`'s Windows, WSL2, iOS and watch jobs run by hand only too (Glenn, 2026-11-30: "Do not wait on visual studio. ... MacOS only for now."): `watch-speech`, `wsl2-functional`, `claude-driver-wall-wsl2`, `windows-wsl2-test`, `wsl2-terminal`, `wsl2-link`, `tailscale-windows`, `windows-nightly`. The macOS client, the macOS and Linux server and the Linux jobs stay in the nightly.
- `nightly.yml`'s `ios-nightly` is back on the schedule (2026-12-03, when the iOS and iPad catch-up began) and runs every iOS test, `tier_pr` and `tier_nightly`, on a simulator device. `ios.yml` stays by hand: the only Mac runners registered are the studio's, where no simulator runs, so it cannot gate a pull request until a fleet Mac that is not the studio (the macbook or mini-m5) is registered with its labels (`nexus-pr`, `macOS`, `ARM64`, `xcode`, `simulator`, and `nexus-nightly` for this job; both iOS jobs ask for `simulator`, which no studio runner carries). With one, the simulator build of `tier_pr_build` and its 78 tests (3.8 s on the macbook) fit the 2 minutes warm, and `ios.yml`'s triggers come back.
- The workflows, the code and the jobs for them stay as they are; nothing is deleted.
- Parked is not unbuilt: before a release is cut, both iOS builds of the commit being cut compile on a Mac with Xcode
  (the device build for `iphoneos` and the simulator build for `iphonesimulator`, as `docs/ios.md` "Building" gives
  them; `gh workflow run ios.yml --ref <branch>` runs the same two). No per-PR job builds iOS while it is parked, so a
  desktop change can break it unseen, as mac mode did (`src/edit_keys.h`, before v1.0.0).

They come back once nexus is feature complete on macOS (Glenn, 2026-11-30), not right after the first release: restore `ios.yml`'s push and pull_request triggers, drop the `if: github.event_name == 'workflow_dispatch'` lines in `ci.yml`, `cache-warm.yml` and `nightly.yml`, warm the runners by hand (`gh workflow run cache-warm.yml --ref main`), and bring each job back inside the 2 minutes before it gates. The roadmap row `platforms-back` (docs/roadmap.sexp) tracks it.
