# v1 parity fixture: PORTS row 51

Row 51 (docs PORTS, v1 1.0.72, PR #1979, main commit 4b7ce7a85 "Keep driver stderr out of retirement notices after a
server swap"): after a swap, the image swapped to writes to the descriptor it shares with the drivers it adopted. v1's
unbuffered stdio could send one notice (a driver's "retired at idle" line, src/server/drivers.cpp:2367-2369) as two
writes, and a driver's own stderr line landed between them. #1979 makes the swapped image gather its own stdio into
whole lines before writing (each line one write request, so a pipe keeps it whole), and drains a held partial line
before the swap's exec and the rollback's exec (an exec skips atexit).

All data here is synthetic: session and driver numbers, build ids (repeated hex digits), paths under /opt/example.
Every expected output was read off main 01058c7a (the same at release v1.0.80 (`6f6b54693`)) and checked by running v1's own code over this fixture
(tests/behaviour/v1-parity/row-51, ROW51_BIND_V1).

Format: tab-separated, `#` lines are comments. Escapes `\n`, `\t`, `\\`; `{c*N}` is N copies of character c; an empty
field is the empty string.

## whole_lines.tsv: the line gatherer (5 cases)

v1 `WholeLines` (src/server/log_stamp.h:54-67, take/rest at src/server/log_stamp.cpp:231-247; kMaxHeld 64 KiB at
log_stamp.h:61). `take` gives every byte up to the last newline and holds the rest; `rest` gives what is held, once.

| case | source |
|---|---|
| fragment-held-until-end | tests/server/log_stamp_test.cpp:94-97 |
| batch-keeps-last-fragment | log_stamp_test.cpp:100-103 |
| rest-gives-tail-once (then the stream stays in service after a failed exec) | log_stamp_test.cpp:106-112 (#1979) |
| under-max-held-is-held | log_stamp.cpp:235-236 (held while under kMaxHeld) |
| max-held-spills-as-is | log_stamp_test.cpp:115-119; log_stamp.cpp:236-237 |

## append_lines.tsv: one writer request per line (4 cases)

v1 `appendLines` (src/server/log_stamp.h:69-80, #1979), used by every write of a gathered stream
(log_stamp.cpp:30-41): each ready line, newline included, is one request; a refused request stops the rest.

| case | source |
|---|---|
| batch-one-request-per-line | log_stamp_test.cpp:82-88 |
| refusal-stops-at-first | log_stamp_test.cpp:89-91 |
| empty-input-no-request | log_stamp.h:73 (loop never runs) |
| single-line | log_stamp.h:74-77 |

## shared_stderr.tsv: the swapped image and an adopted driver on one descriptor (5 cases)

v1 `useInheritedRelay` (log_stamp.cpp:156-174, called for `serve` with a swap descriptor at src/server/main.cpp:323)
and `flushBeforeExec` (log_stamp.cpp:150-154, called before the swap's exec at src/server/server.cpp:1217 and the
rollback's at server.cpp:3686). v1 gathers only when descriptor 2 is a pipe (its log relay), and gathers descriptor 1
too when it is the same pipe. Lines are not stamped here: v1's relay stamps them (another row).

| case | source |
|---|---|
| driver-mid-retirement-notice: the notice cut 33 bytes from its end, the driver's line between, a partial tail drained twice (no duplicate) | log_stamp_test.cpp:123-157 (#1979's own test) |
| stdout-on-same-pipe-gathered-too | log_stamp.cpp:162-173 |
| rollback-drains-going-back-tail: the "going back" line (server.cpp:3682) then a partial line drained before the rollback exec | server.cpp:3682-3690 |
| failed-exec-keeps-stream-in-service: drained tail goes out, later bytes still flow | server.cpp:1219-1221; log_stamp_test.cpp:111-112 |
| batch-of-lines-then-driver: whole lines go out at once, the fragment waits | log_stamp.cpp:52-57, 231-241 |

## What v2 must keep, and where

v2's swap is not an exec: the core starts a new engine with the core's own stderr (core/supervisor/peer.cpp
start_side, handle 2; core/boot/boot.cpp:237), and drivers inherit the engine's descriptor 2
(app/drivers/process_posix.cpp spawn: only 0 and 1 are redirected) and are adopted across the swap
(detach_for_handover/adopt). So the same interleaving can happen on v2's shared destination, which is the core's
boot.log (a regular file) rather than a pipe. The behaviour test therefore also runs the shared_stderr cases on an
O_APPEND regular file for v2 (one write of a whole line stays whole there too); v1's code is checked on the pipe only,
as v1 gathers only there. "drain" in v2 is: before the engine hands over (the swap) and before a rollback start.
