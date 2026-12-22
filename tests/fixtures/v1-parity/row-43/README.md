# v1 parity fixture: PORTS row 43 (v1.0.72, PR #1750)

Row: "Commands run independently of staged files and uploads; mutations and goals wait behind an uploading prompt,
queries pass; a stop cancels the stopped AI's in-flight sends". v2 home: `app/window/window_shell.cpp`, A10.
Done check: a window test with a pending upload runs `/usage` at once, holds `/goal` until the upload lands, and a stop
cancels the send.

Source: main `01058c7a`, the same at release v1.0.80 (`6f6b54693`), PR #1750 = commit `1b3f8284c`. All data is synthetic (AIs `f1`, `f2`; sessions 17, 18; file
contents of a few bytes). The upload transport is a fake nexus-receive, as in v1's own test: an ok call answers
`incoming/u<n>/<name>`, n counting every receiver call (failed ones too); a failing call exits 1 with the given stderr.

## v1 behaviour, with its source lines (01058c7a, the same at v1.0.80)

| Rule | Source |
|---|---|
| Bare `/info`, `/usage`, `/name`, `/model`, `/effort`, `/agents` are queries: they pass an uploading prompt | `policy/rules/client/window.star` 1163 (`prompt_query`); `src/frame_host.cpp` 2279 |
| Every other Nexus command, and `/goal`, waits in submission order behind the upload (`afterUpload_`) | `src/frame_host.cpp` 2279-2282; `docs/policy.md` 1223-1224 |
| A command leaves ready files for the next prompt; `/goal <text>` takes them on Enter, sent as `/goal <paths>\n<text>` | `src/frame_host.cpp` 602 `deliver` (the `/goal ` + markers line), take at ~2276; `docs/policy.md` 1225-1226 |
| A command makes no send chirp because of a ready file | `src/view.cpp` 6528 |
| A command is not refused while an upload is pending ("An attachment is uploading..." is for prompts only) | `src/frame_host.cpp` 1348, 2223 |
| The queue drains after the upload, on success and on failure; a deferred `/goal` starts the next upload | `src/frame_host.cpp` 722 `finishUpload` |
| A failed first upload restores the prompt to held, its files to ready, and says `Attachment upload failed for <name>. <stderr>` | `src/frame_host.cpp` 671; `completeUpload` |
| `/stop`, `/stop all`, Command-Escape cancel this AI's in-flight upload and its queued commands; bubble gone on the press | `src/frame_host.cpp` 702 `cancelUploads`, 2295, 2308 |
| A cancelled queued setting (not a prompt) is said: `Queued commands for <ai> were cancelled.` | `src/frame_host.cpp` 711 |
| The worker checks the cancel before each file: stopped before it runs, the receiver is never called | `src/frame_host.cpp` 656 |
| A late upload result after a stop sends nothing and restores nothing (no held text, no files) | `src/frame_host.cpp` 722-727; `models/UploadOrder.tla` `NoLateSend`, `InOrder` |
| A stop on another AI leaves this AI's upload and queue alone | `docs/policy.md` 1275-1277; test case "other" |

v1's own tests: `tests/window/test_input.cpp` `commandsDuringUpload` (12046) with the `commandsDuringUpload` and
`stopDuringUpload` (15333) entries, and `sendCarriesTheLoadingOnesOver` (12189, lines 12245-12275).

## Cases

| File | From |
|---|---|
| 01-queries-pass-mutations-wait | `commandsDuringUpload()` |
| 02-first-upload-fails-queue-still-drains | `commandsDuringUpload("", true)` |
| 03-stop-escape-before-worker | `commandsDuringUpload("escape", false, true)` |
| 04-stop-other-ai-keeps-upload | `commandsDuringUpload("other")` |
| 05-stop-after-worker-returned | `commandsDuringUpload("/stop")` |
| 06-stop-all-cancels-queued-setting | `commandsDuringUpload("/stop all", true)` |
| 07-stop-before-worker | `commandsDuringUpload("/stop", false, true)` |
| 08-command-leaves-ready-file | `sendCarriesTheLoadingOnesOver` 12245-12275 |
| 09-unknown-slash-line-is-a-prompt | `docs/policy.md` 1225-1226 and `deliver` (not in v1's test) |

## Format

One step per line; `#` starts a comment. `\n` in a text is a newline.

- `ai <name> <session>`: an AI tab bound to that session. `tab <name>`: select it.
- `receiver ok` | `receiver fail <stderr>`: the fake nexus-receive's answer from now on.
- `stage <file> <bytes>`: stage a file in the active tab (loading). `load <file>`: it finishes loading (ready).
- `enter <text>`: type and press Enter. `enter-full <text>`: Command-Enter. `escape-full`: Command-Escape.
- `worker`: the upload worker runs to its end (the window has not consumed it). `frame`: the window consumes it.
- `expect sent <kind|*> <session|*> <text|*>`: the next action sent to the server, in order. Kinds as v1 names them
  (`Send`, `TakeQueue`, `Stop`); `*` where v1's test does not pin the field.
- `expect sent-all-stop`: every action sent since the last check is a Stop, at least one.
- `expect no-more-sent`: nothing else was sent.
- `expect upload-pending yes|no`, `expect receiver-calls <n>`, `expect ready <files|none>`,
  `expect loading <files>`, `expect staged <n>`, `expect sending-bubbles none|some`, `expect send-chirps <n>`.
- `expect draft-empty`; `expect held [text]` (no text: nothing held); `expect problem [text]` (exact; none: empty).
