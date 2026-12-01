# Harness review

Each harness reads the drivers and the tool schemas its own way. A schema one harness refuses can stop the AIs on
that harness completely while every other harness is fine. The AIs who run on a harness are the best readers of a
change that touches it, so a pull request that changes a harness's driver or the tool schemas is reviewed by those
AIs before it merges. The review informs the merge and never blocks it. If no verdict arrives within one hour, the
merge goes ahead and the pull request says so.

The automated schema checks (`tools/schemacheck`, docs/ci-tiers.md "Tool schemas") catch the rules we already know.
This review catches the rules nobody has written down yet.

## What a change names

`tools/harness_review/paths.txt` maps changed paths to harnesses. The first `path` rule that matches a file decides:

- `drivers/claude/**` names claude.
- An rpc harness's own files (`nexus_rpc/<harness>_account.py`, `drivers/rpc/*<harness>*`, `fixtures/<harness>-*`)
  name that harness.
- The rest of `drivers/rpc` names codex, grok, antigravity and muse, because all four run it.
- The shared contract (`src/driver/protocol.*`, `docs/driver-protocol.md`, `src/server/driver_table.*`,
  `tests/driver/tool_cases.json`, the schema check) names all five.
- A file that defines tools (`*_tool.py`, `*_tools.py`, `toolkit.py`, `drivers/claude/src/*.ts`) names all five when
  its diff changes a schema line. The drivers advertise the same tools.

Which AI runs which harness is in the server's `ais.json`, never in this repository. The lander gives it at run time
in a reviewers file outside the repository, one line per AI: `<harness> <bus name>`, for example `antigravity ada`.

On every pull request, the `server-policy` CI job writes "Harness review owed: antigravity (paths ...)" to its
summary, or "No harness review owed". That step fails only if the script itself fails.

## What an AI on the harness sees

A bus message with the subject `harness review #N <harness>: please review`. Its body has:

- The pull request's title and URL.
- Why the AI is being asked: the paths that named its harness.
- When it was asked, and when the hour ends.
- A diff summary (`path | +added -removed`).
- The hunks that touch tool schemas or the harness's driver. Schema hunks come first, and the hunks are cut to fit
  a bus message, with a note saying how much was cut.

## How the AI answers

The AI sends one message with `nexus_bus_send` to the lander's bus name, which the message gives. The subject is
`harness review #N <harness>: approve` when the harness would not trip on anything, or
`harness review #N <harness>: concerns` when it would. The body is what the AI saw, in its own words: for concerns,
what fails and where. The lander posts those words on the pull request, marked as that AI's.

## What the lander does

From a clone of the repository, with `gh` signed in and the lander's own `nova-bus` hooked in:

```sh
python3 tools/harness_review/harness_review.py affected --base origin/main     # which harnesses, and why
python3 tools/harness_review/harness_review.py ask --pr N --reviewers ~/harness-reviewers --as <your bus name>
python3 tools/harness_review/harness_review.py ask --pr N --reviewers ~/harness-reviewers --as <your bus name> --send
python3 tools/harness_review/harness_review.py status --pr N
python3 tools/harness_review/harness_review.py record --pr N --from ada --harness antigravity --verdict approve --text body.txt
```

- `ask` without `--send` is a dry run. It prints every message and the comment it would post.
- `ask --send` sends each message with `nova-secrets exec --only NOVA_BUS_PASSWORD -- nova-bus send --as <you> --to
  nexus/<name>`, then posts one comment saying who was asked, for which harness, at what UTC time, and that the merge
  does not wait past one hour. A harness with no AI in the reviewers file is listed as not asked. A failed send is
  named in the comment and exits 1.
- `record` posts a verdict on the pull request in the AI's own words, read from the message body saved to a file.
- `status` reports each harness as one of:
  - waiting, N min left
  - approved
  - concerns raised: read them
  - no verdict within 1 h: proceed

  If some AIs approved and others stayed silent past the hour, it reports "approved by X; no verdict from Y within
  1 h: proceed". It exits 0 unless the command was used wrongly or `gh` failed. Every failure prints its cause and
  how to fix it.

## The one-hour rule

The merge waits at most one hour after `ask`. Concerns are read and answered before the merge. Approval lets the
merge go ahead at once. If no one answers, the merge goes ahead after the hour, and `status` says so in its own
words.
