# v1 parity fixture: PORTS row 41 (server terminal mouse reports)

PORTS row 41: v1 1.0.72, PR #1909 (main commit 97ff7bd25, read at main 01058c7a; the same at v1.0.80, `6f6b54693`). Behaviour: a server terminal tab sends
mouse reports to the server program when the program asks for them. Reports use SGR encoding with server-grid
coordinates, and orphan releases are dropped. Done check: a terminal with `?1006h` gets SGR reports with grid
coordinates for a click.

`cases.tsv` lists 33 steps that run in order against one tab. Its header gives the columns. Each step names its source:

- `T<n>`: `tests/window/test_terminal_frames.cpp` at 01058c7a, `mouseReports()` (lines 209-299). This is v1's
  own check of the frame host through a fake link. Steps 1-20 and 31-33 follow it in order.
- `S<n>`: source lines at 01058c7a, for edges v1's test does not reach:
  - `src/terminal_pointer.h` 17-35 (`TerminalPointer::route`): a wheel is routed only on a hit (19). A press takes the
    drag only on a hit with no owner (20-23). A move follows the owner, or the hit when no one owns the drag (25).
    A release is routed only for the owner (26-33). A hit means over the grid, Shift up, and mouse reports on. Steps
    21-25 and 30.
  - `src/remote_terminals.cpp` 448-505 (`RemoteTerminals::pointer`): a press with button > 2 is refused (462). A
    release with another button is ignored (463). Points outside the grid are clamped to the server grid (493-494).
    Output is sent only while connected and running (502). Step 26.
  - `src/remote_terminals.cpp` 98-104 (`received`, not connected): each tab's outstanding drag is cancelled. The cancel
    goes through `pointer` with `live` false, so no bytes go out (502), but the drag owner is cleared, so a later
    release is dropped. Steps 28-30.
  - `src/remote_terminals.cpp` 273-277 (`update`): a tab that is hidden with a press outstanding sends the release at
    its last point. Step 15 (also T280).

Facts the cases rely on (v1, docs/terminals.md "Mouse input" at 01058c7a, line 35 on):
- Each report is exactly one `TerminalInput` action for the tab's terminal (`(7<<32)|1` here). The wire gets no new
  field (T241-248 `report`: one action, kind TerminalInput, that terminal, those bytes).
- SGR (`?1006`) encodes `ESC [ < Cb ; Cx ; Cy M` for a press or motion and `... m` for a release. Cx and Cy are
  1-based server-grid cells. Cb is 0 for the primary button, +32 for motion (32 for a drag with button 0, 35 for
  motion with no button under `?1003`), and 64 for wheel up (one line, delta.y = -1, T271-277).
- `1002` adds drags and `1003` adds motion with no button held (step 18 is a bare move under 1003). With no mouse mode
  set, the view keeps everything (steps 31-33).
- Shift leaves the press to the view's own selection, and its release never reaches the program (steps 6-7).
- A captured drag stays with the terminal outside the grid and is clamped to the last cell, 80;24 (steps 9-10). The
  v1 test derives the edge as the server grid capped by the window's copy. This fixture assumes a copy of at least
  80x24, which v1's iPad 13-inch window had.
- Cancelling a pointer or hiding the tab releases the button at the last point (steps 15 and 20).

All data is synthetic: one invented terminal, with no names, accounts or hosts.
`tests/behaviour/v1-parity/row-41/check_fixture.py` is a reference model of the v1 rules above. It replays these cases
without a build, so the fixture is shown to agree with itself.
