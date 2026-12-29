# The first morning on v2

Use a Linux unified build with the Prax window enabled. This is a test-only
overlay on 8c51c4e35. It runs no switch against an installed application.
Every launch gets a temporary HOME, five synthetic projects, mock logins and
scripted child processes. CTest runs five rotations. Each harness takes each
of the five jobs once.

From the root of the checkout, with the build directory in `build`, run

```sh
cmake -S . -B "$build" -DNEXUS_FIRST_MORNING=ON
cmake --build "$build" --target app_morning
python3 -I app/tests/days/build_morning_v1.py clang++ "$build/morning-old"
MORNING_V1_READER="$(realpath "$build/morning-old")" \
  ctest --test-dir "$build" -j 5 --no-tests=error -R '^app_morning_' --output-on-failure
```

The reader needs local Git object 6f6b54693ddc (v1.0.80). It builds just
that release's Store and a small inspector. Without MORNING_V1_READER the
day only compares bytes before going back. A full rollback run must show
V1 BEFORE and V1 BACK for each seed, plus unchanged client and server
trees both before and after going back. The initial v1 writer creates its
normal gate file before we capture the baseline. Compare file contents,
paths and link targets, independently checking the attachment in the project.

The importer runs in separate processes using the commands in
`tools/nexus-switch` (import, release, self-check, check-homes). The
server and the rendered window use real Engine, Prax, Sync and disk state.
Only the sign-ins, launcher stubs, transport between server and window,
and harnesses are fixtures. We exercise the hold and its release file,
a simulated hour, orderly shutdown, and a second fresh process. The
script compares v1 even when a desktop assertion fails.

The v1 title order is in src/sync/tab_sessions.cpp sessionLabel, also
used by the archive list at src/frame_host.cpp:3359. Garden and Winter
are personal names. Field is the harness name. All first prompts are
identical on purpose. Inspect held /load separately from the released
archive IDs and their names. An empty list during inspection can hide
a perfectly intact archive.

A child outliving a turn is represented as v1 persists it, working with
no open turn (src/server/supervisor.cpp:2642). The observation is one
continuation, never child process survival. Count input frames, which can
carry the same text in multiple fields. Check the queued attachment by
its placed path and bytes, with the path before the words. The result
covers the old Store and desktop on Linux. It does not launch the v1 GUI,
run macOS install scripts, or authenticate to any provider.
