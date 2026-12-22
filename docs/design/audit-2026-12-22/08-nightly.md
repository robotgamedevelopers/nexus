# 08 - nightly.yml red 12-18 to 12-21

## 1. Summary

- One cause for all 39 failures each night: the fleet's job-started hook (`.nova-ci-rules/job-started.sh`, step "Set up runner") refuses a `schedule` job of `nightly.yml` outside 01:00-07:00 America/New_York, and every scheduled run since 12-18 started between 10:00 and 14:04 Eastern.
- The cron is `17 9 * * *` (04:17 ET, in the window), but GitHub fires it 6-10 hours late; the window rule reached the runners between 12-17 15:52Z and 12-18 15:48Z, and that is the change, not the workflow.
- This is not the hetzner-2/3 rustup fault: no nightly job ran on a hetzner runner, and no job got past "Set up runner".

## 2. Failing jobs by cause

| Cause | Jobs | Runners (12-18 and 12-21) | Proof |
|---|---|---|---|
| A. Job-started hook refuses a scheduled nightly outside 01:00-07:00 ET | All 39 each night, `core-models-v2` included (list below) | mini-m5-nexus-nightly-1, hulk-nexus-nightly-1, amd-1-nexus-nightly-1, mini-m5-2, amd-1-1, amd-1-2, amd-2-1, amd-3-2, captain-win-robotgamedevelopers-nexus-1 | See the receipts below |

The 39 jobs: model-window, model-large, agents-soak, mock-first-run (both), claude-driver-macos, claude-driver-linux, macos-debug, macos-release, sanitizers-macos (units, walks 1-4), sanitizers-linux (units, walks 1-2), linux-nightly, ios-nightly, linux-from-source, windows-from-source, tailscale-rosetta / tailscale-macos and tailscale-linux, linux-window-release, android-nightly, claude-driver-wall-macos (4), claude-driver-wall-linux (4), model / shards, model / build, python-native, server-lock, frame-budget, core-models-v2. The 9 skipped jobs are the 8 parked Windows/WSL jobs and the `model / model` matrix, which needs `model / shards`. That is why a run has 48 jobs, not 133.

12-19 has 38 failures plus `model-large` cancelled after 24 h (86401 s). It waited for a `tlc-large` runner and never started.

Receipts:
- `core-models-v2`, the exact step. Jobs 155257119291 (12-18, hulk-nexus-nightly-1), 155827528254 (12-19), 156266142581 (12-20) and 157035872032 (12-21) ran on amd-1-nexus-nightly-1 with labels `self-hosted,nexus-nightly,Linux,X64,tlc`. Each took 2-3 s. "Set up job" is the last step with any status. "Set up runner" (the hook) and every later step have no conclusion.
- No job has a log line. `GET /actions/jobs/<id>/logs` gives `BlobNotFound` (HTTP 404) for all 155 failing jobs across the 4 nights. The run log archive for 50876271353 is an empty zip. No job has check-run annotations.
- The pattern is the same on every job. On all 4 nights, no job ran a step past "Set up job"/"Set up runner". The longest failure was 6 s (12-21). This happened on every runner pool: nightly, PR and Windows.
- Last good hook, from run 50093590207 on 12-17, job 154446043017 on mini-m5-nexus-nightly-1:
  `2026-12-17T15:51:05Z A job started hook has been configured by the self-hosted runner administrator`
  `2026-12-17T15:51:19Z CI rule: a schedule job has no time limit`
  The window rule did not exist then.
- The rule, from `tools/toolkit/assets/fleet/README.md` on origin/main (lines 1560 and 1570-1571, added to this repo by d8e93bdaa on 12-19, the nova-tools v2.0.152 pin):
  "`schedule` | a caller named `nightly.yml` ... runs from 01:00 to 07:00 America/New_York"
  "The start hook refuses a nightly outside its window, including a job queued past 07:00"
- Run start times, all outside 06:00-12:00Z: 12-18 15:48Z (10:48 ET), 12-19 15:00Z (10:00 ET), 12-20 15:16Z (10:16 ET), 12-21 19:04Z (14:04 ET).
- The last green `core-models-v2` was job 153879341260 in run 49884950516 (12-16 23:00-23:07Z), before the rule. Run 50093590207 (12-17) was cancelled by hand at 15:54Z with core-models-v2 in flight. That run's one failure is `model / model (models-apps 1/4)`.

Workflow changes on main from 12-16 green (e93de2594) to 12-18 (279cf3c1e): only 964c04e2d (Stella, 12-17). It adds one step to `model-large` ("Check the nightly scheduler's Go decisions...") and one line to ci.yml. Nothing changed from 279cf3c1e to 73f5e722b. Neither diff explains jobs that fail before their first step on every runner. The cron (`17 9 * * *`) has not changed since 11-10.

## 3. Fixes

A. Hook window vs a late GitHub cron. One cause, and it is fleet policy meeting the workflow trigger.
- Now, to give v2 its model check: dispatch by hand, `gh workflow run nightly.yml --ref main -f only=core-models-v2`. The README says a manual run (no `nexus_nightly` marker) has no time limit. nightly.yml has no `nexus_nightly` input, so the hook should treat it as manual. This is a write to GitHub, so I did not run it.
- Lasting fix, workflow code: `.github/workflows/nightly.yml` lines 11-13 (`on: schedule: - cron: "17 9 * * *"`). GitHub's schedule can fire hours late, so it cannot meet a 6-hour window. Move nightly.yml onto the nexus-nightly scheduler as `docs/nightly-install.md` says: `run-name: nexus-nightly ${{ inputs.nexus_nightly }}`, a `nexus_nightly` workflow_dispatch input, cron removed, enrolled with its SHA-256 pin, and the scheduler service running.
- Or fleet work: let the hook accept a `schedule` nightly that starts late. That is an admin decision for Rowan. Note also that the 12-16 green run ran from 12-16 19:29Z into 12-17 07:xxZ, so all 133 jobs may not fit in 6 hours on the current nightly runners even when started on time (UNVERIFIED).
- No fix for rustup on hetzner-2/3 touches any of these jobs.

## 4. UNVERIFIED

- The hook's own refusal line. No log exists on GitHub, so I cannot quote it. Confirm in `~/.local/state/nova/ci-jobs.log` or the runner `_diag` on hulk/amd-1/mini-m5 (no ssh from me). I also do not know why the logs are missing (BlobNotFound) when the 12-17 hook output was logged.
- When the hook update reached the runners. From job behaviour it was between 2026-12-17 15:52Z and 2026-12-18 15:48Z. The repo pin came later (12-19), so it was deployed straight from nova-tools. I did not check fleet-changes records.
- Why GitHub fires the 09:17Z cron 6-10 h late.
- Whether a manual dispatch passes the hook. There has been no nightly workflow_dispatch since 12-12 to show it.
- Who cancelled run 50093590207 at 12-17 15:54Z. The API gives only the triggering actor (gafferongames).
