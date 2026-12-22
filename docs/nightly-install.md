# Fleet nightlies

The [server build](builds.md) includes `bin/nexus-nightly`. One Nexus v1 server
owns the queue through [services.json](service-migration.md). There is no driver
binding, separate OS timer, rental provider or hosted runner fallback.

## Daily policy

At 01:00 in America/New_York, take the commits on each enrolled ref since the
previous 01:00, excluding the new boundary. The wall clock controls this window,
including the two Sundays when daylight saving time changes. Open one queue on
the repeated 01:00. A restart within the window uses the saved queue.

1. Run workflows for changed projects first.
2. Schedule the unfinished work on other projects. Keep the original due date
   across nights. Cancellation, skipped work and work that never started count
   as unfinished. A test failure with a verdict is a completed run.
3. Shuffle the remaining work. Within a tier give each project one turn
   before taking a second workflow from any project. Oldest missed work goes
   first within a project. A workflow runs at most once per night.

A turn is one provider workflow run, including its matrix. `parallel` counts
runs queued or executing, not individual matrix jobs. The first plan looks
back seven days for cancelled scheduled runs. Every dispatch is recorded
before submission. If the reply is lost, the scheduler recovers by its unique
title. It reserves the slot for that night instead of dispatching a duplicate.

At 07:00 stop dispatch, force-cancel GitHub runs and cancel Forgejo runs,
including those still queued. Keep polling until the provider confirms
completion. A restart past the deadline starts with cancellation. No hourly
or daytime queue starts. Keep ordinary push, pull request and manual runs
separate. A manual dispatch must leave the reserved input blank.

Provider cancellation is asynchronous. A sleeping server, network outage or
provider failure can delay termination. Keep the supervisor up and check
`status` and the service log after cutoff. Use dedicated owned nightly runners
separate from daytime CI so even a stalled remote cancellation cannot hold a
daytime runner. Enrollment refuses workflow and job concurrency groups,
which can block a daytime job even if it uses a different runner. Use
dispatch-only workflows and install the fleet's 07:00 cutoff hook before
activation. Keep resources such as build directories and locks separate.

## Enroll a workflow

* Label only **permanently owned** nightly runners `nexus-owned`. Disable
  autoscaling for that pool. Never use a rental, including spot instances.
  With no eligible capacity leave the work queued until cutoff.
* Use one dedicated, reviewed workflow file on a protected ref. Remove its
  former cron before activation. Keep ordinary CI in separate files. The
  scheduler cancels any leftover scheduled run on an enrolled file.
* Use the layout below. Each job must spell out a single static label list
  containing both required labels. Add platform labels as needed. Reusable
  job calls and computed runner selections require migration before enrollment.
  Review all actions, scripts and dependencies for resource provisioning.
  Pin the exact file bytes with SHA-256. The dispatcher rechecks the pin on
  every start. Provider dispatch accepts a ref, so protect it against changes
  between review and dispatch. A digest alone cannot enforce runner ownership.
* On GitHub use `.github/workflows`, on Forgejo `.forgejo/workflows`.

```yaml
name: Nightly tests
run-name: nexus-nightly ${{ inputs.nexus_nightly }}
on:
  workflow_dispatch:
    inputs:
      nexus_nightly:
        description: Reserved for the scheduler
        type: string
jobs:
  suite:
    runs-on: [self-hosted, nexus-owned, Linux, X64]
    steps:
      - uses: actions/checkout@11d5960a326750d5838078e36cf38b85af677262
      - run: make test
```

## Enable and verify

Use the server login. Create `~/.nexus/server/nightly` with mode 0700.
In that directory place `config.json` with the actual repository names,
workflow basenames and digests. A host other than github.com selects the
Forgejo HTTPS API. Only list hosts administered by the operator.
The scheduler needs repository read access and Actions dispatch and cancel.
It uses the login's authenticated GitHub CLI and, for Forgejo only, the
operator's private regular file `<host>.token` (0600) in this directory.
Keep credentials out of manifests, logs and inventory.

```json
{
  "parallel": 2,
  "projects": [
    {
      "host": "github.com",
      "repo": "example/project",
      "ref": "main",
      "workflows": [
        {"file": "nightly.yml", "sha256": "replace-with-64-lowercase-hex-digits"}
      ]
    }
  ]
}
```

`nexus-nightly check` checks access to workflow sources, digests and runner
labels. `nexus-nightly plan` prints the queue without writing or dispatching.
A preview before 01:00 cannot include later commits and the random order can
change. Neither command checks runner registrations or starts a job.

Add this row to the server's existing services array. Substitute the server
login's absolute home throughout and include the directory containing gh in PATH.
Keep all other services intact.

```json
{
  "name": "nightly",
  "owner": "nexus-server",
  "enabled": true,
  "every": 0,
  "argv": ["/ABSOLUTE/HOME/.nexus/server/current/bin/nexus-nightly", "serve"],
  "cwd": "/ABSOLUTE/HOME/.nexus/server/nightly",
  "env": {
    "HOME": "/ABSOLUTE/HOME",
    "PATH": "/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin"
  },
  "log": "/ABSOLUTE/HOME/.nexus/server/nightly/service.log"
}
```

Validate the replacement with `nexus-server services check`, then use
`nexus-server services reload` and `nexus-server services status`.
`nexus-nightly status` reads the last atomic state file. Confirm an owned runner
took a representative job and verify that Active is empty after the cutoff.
The process reads config at startup. Restart it to pick up an inventory change.
To roll back, first confirm no active nightlies, then disable the row and reload.
Keep state.json for the next start.
