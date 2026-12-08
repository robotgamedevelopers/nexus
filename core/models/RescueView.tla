----------------------------- MODULE RescueView -----------------------------
(***************************************************************************)
(* Formal model of Nexus Core Layer 9 (core/rescue/): Minimal Bare-Metal   *)
(* Rescue View. Models activation (manual chord, no good build, crash-     *)
(* loop), chord isolation, PTY input routing, VT/grid cursor & scrollback  *)
(* bounds, bounded OSC buffer, alt-screen isolation, resize clamping, and  *)
(* safe return to application only when a good build is ready.             *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS MaxRows, MaxCols, MaxScrollback, MaxOsc, Mode

VARIABLES
    mode,           \* "app" | "rescue"
    trigger,        \* "none" | "chord" | "no_good_build" | "crash_loop"
    screen,         \* "main" | "alt"
    rows,           \* 1..MaxRows
    cols,           \* 1..MaxCols
    scrollback,     \* 0..MaxScrollback (+1 in scrolloverflow witness)
    viewOffset,     \* 0..scrollback (0 when alt)
    cursorRow,      \* 0..rows-1 (+oob in cursoroob witness)
    cursorCol,      \* 0..cols-1 (+oob in cursoroob witness)
    savedRow,       \* 0..rows-1
    savedCol,       \* 0..cols-1
    pendingWrap,    \* BOOLEAN
    ptyOpen,        \* BOOLEAN
    goodBuildReady, \* BOOLEAN
    oscState,       \* "ground" | "osc" | "osc_truncated"
    oscBytes,       \* 0..MaxOsc (+1 in oscunbounded witness)
    chordLeaked     \* BOOLEAN (always FALSE unless Mode = "chordleak")

vars == <<mode, trigger, screen, rows, cols, scrollback, viewOffset,
          cursorRow, cursorCol, savedRow, savedCol, pendingWrap,
          ptyOpen, goodBuildReady, oscState, oscBytes, chordLeaked>>

Min(a, b) == IF a < b THEN a ELSE b

Init ==
    /\ mode = "app"
    /\ trigger = "none"
    /\ screen = "main"
    /\ rows = MaxRows
    /\ cols = MaxCols
    /\ scrollback = 0
    /\ viewOffset = 0
    /\ cursorRow = 0
    /\ cursorCol = 0
    /\ savedRow = 0
    /\ savedCol = 0
    /\ pendingWrap = FALSE
    /\ ptyOpen = FALSE
    /\ goodBuildReady = TRUE
    /\ oscState = "ground"
    /\ oscBytes = 0
    /\ chordLeaked = FALSE

ActivateByChord ==
    /\ mode = "app"
    /\ mode' = "rescue"
    /\ trigger' = "chord"
    /\ ptyOpen' = TRUE
    /\ UNCHANGED <<screen, rows, cols, scrollback, viewOffset, cursorRow, cursorCol,
                   savedRow, savedCol, pendingWrap, goodBuildReady, oscState, oscBytes, chordLeaked>>

ActivateNoGoodBuild ==
    /\ mode = "app"
    /\ trigger' = "no_good_build"
    /\ mode' = "rescue"
    /\ ptyOpen' = TRUE
    /\ goodBuildReady' = FALSE
    /\ UNCHANGED <<screen, rows, cols, scrollback, viewOffset, cursorRow, cursorCol,
                   savedRow, savedCol, pendingWrap, oscState, oscBytes, chordLeaked>>

ActivateCrashLoop ==
    /\ mode = "app"
    /\ mode' = "rescue"
    /\ trigger' = "crash_loop"
    /\ ptyOpen' = TRUE
    /\ goodBuildReady' = FALSE
    /\ UNCHANGED <<screen, rows, cols, scrollback, viewOffset, cursorRow, cursorCol,
                   savedRow, savedCol, pendingWrap, oscState, oscBytes, chordLeaked>>

AppRecovered ==
    /\ ~goodBuildReady
    /\ goodBuildReady' = TRUE
    /\ UNCHANGED <<mode, trigger, screen, rows, cols, scrollback, viewOffset, cursorRow, cursorCol,
                   savedRow, savedCol, pendingWrap, ptyOpen, oscState, oscBytes, chordLeaked>>

RecoverToApp ==
    /\ Mode # "stuckactive"
    /\ mode = "rescue"
    /\ goodBuildReady
    /\ mode' = "app"
    /\ trigger' = "none"
    /\ ptyOpen' = FALSE
    /\ UNCHANGED <<screen, rows, cols, scrollback, viewOffset, cursorRow, cursorCol,
                   savedRow, savedCol, pendingWrap, goodBuildReady, oscState, oscBytes, chordLeaked>>

ToggleCloseByChord ==
    /\ Mode # "stuckactive"
    /\ mode = "rescue"
    /\ goodBuildReady
    /\ mode' = "app"
    /\ trigger' = "none"
    /\ ptyOpen' = FALSE
    /\ UNCHANGED <<screen, rows, cols, scrollback, viewOffset, cursorRow, cursorCol,
                   savedRow, savedCol, pendingWrap, goodBuildReady, oscState, oscBytes, chordLeaked>>

ChordWhileAppFault ==
    /\ Mode = "chordleak"
    /\ mode = "app"
    /\ chordLeaked' = TRUE
    /\ UNCHANGED <<mode, trigger, screen, rows, cols, scrollback, viewOffset, cursorRow, cursorCol,
                   savedRow, savedCol, pendingWrap, ptyOpen, goodBuildReady, oscState, oscBytes>>

RouteInput ==
    /\ mode = "rescue"
    /\ ptyOpen
    /\ UNCHANGED vars

DoNewline ==
    LET scrollNow == cursorRow + 1 = rows
        newSb == IF scrollNow /\ screen = "main"
                 THEN IF Mode = "scrolloverflow" THEN scrollback + 1 ELSE Min(MaxScrollback, scrollback + 1)
                 ELSE scrollback
        newView == IF scrollNow /\ screen = "main" /\ viewOffset > 0 /\ viewOffset < newSb
                   THEN viewOffset + 1 ELSE viewOffset
    IN /\ mode = "rescue"
       /\ pendingWrap' = FALSE
       /\ cursorRow' = IF scrollNow THEN cursorRow ELSE cursorRow + 1
       /\ scrollback' = newSb
       /\ viewOffset' = newView
       /\ UNCHANGED <<mode, trigger, screen, rows, cols, cursorCol, savedRow, savedCol,
                      ptyOpen, goodBuildReady, oscState, oscBytes, chordLeaked>>

FeedChar ==
    /\ mode = "rescue"
    /\ IF ~pendingWrap THEN
           /\ IF cursorCol + 1 < cols THEN
                  /\ cursorCol' = IF Mode = "cursoroob" THEN cursorCol + 2 ELSE cursorCol + 1
                  /\ pendingWrap' = FALSE
              ELSE
                  /\ cursorCol' = cursorCol
                  /\ pendingWrap' = TRUE
           /\ UNCHANGED <<cursorRow, scrollback, viewOffset>>
       ELSE
           LET scrollNow == cursorRow + 1 = rows
               newSb == IF scrollNow /\ screen = "main"
                        THEN IF Mode = "scrolloverflow" THEN scrollback + 1 ELSE Min(MaxScrollback, scrollback + 1)
                        ELSE scrollback
               newView == IF scrollNow /\ screen = "main" /\ viewOffset > 0 /\ viewOffset < newSb
                          THEN viewOffset + 1 ELSE viewOffset
           IN /\ cursorRow' = IF scrollNow THEN cursorRow ELSE cursorRow + 1
              /\ cursorCol' = IF cols = 1 THEN 0 ELSE 1
              /\ pendingWrap' = (cols = 1)
              /\ scrollback' = newSb
              /\ viewOffset' = newView
    /\ UNCHANGED <<mode, trigger, screen, rows, cols, savedRow, savedCol,
                   ptyOpen, goodBuildReady, oscState, oscBytes, chordLeaked>>

FeedNewline ==
    /\ mode = "rescue"
    /\ DoNewline

EnterAlt ==
    /\ mode = "rescue"
    /\ screen = "main"
    /\ screen' = "alt"
    /\ savedRow' = cursorRow
    /\ savedCol' = cursorCol
    /\ viewOffset' = 0
    /\ pendingWrap' = FALSE
    /\ UNCHANGED <<mode, trigger, rows, cols, scrollback, cursorRow, cursorCol,
                   ptyOpen, goodBuildReady, oscState, oscBytes, chordLeaked>>

LeaveAlt ==
    /\ mode = "rescue"
    /\ screen = "alt"
    /\ screen' = "main"
    /\ cursorRow' = Min(savedRow, rows - 1)
    /\ cursorCol' = Min(savedCol, cols - 1)
    /\ pendingWrap' = FALSE
    /\ viewOffset' = Min(viewOffset, scrollback)
    /\ UNCHANGED <<mode, trigger, rows, cols, scrollback, savedRow, savedCol,
                   ptyOpen, goodBuildReady, oscState, oscBytes, chordLeaked>>

ScrollViewUp ==
    /\ mode = "rescue"
    /\ viewOffset' = IF screen = "alt" THEN 0 ELSE Min(scrollback, viewOffset + 1)
    /\ UNCHANGED <<mode, trigger, screen, rows, cols, scrollback, cursorRow, cursorCol,
                   savedRow, savedCol, pendingWrap, ptyOpen, goodBuildReady, oscState, oscBytes, chordLeaked>>

ScrollViewDown ==
    /\ mode = "rescue"
    /\ viewOffset' = IF screen = "alt" \/ viewOffset = 0 THEN 0 ELSE viewOffset - 1
    /\ UNCHANGED <<mode, trigger, screen, rows, cols, scrollback, cursorRow, cursorCol,
                   savedRow, savedCol, pendingWrap, ptyOpen, goodBuildReady, oscState, oscBytes, chordLeaked>>

Resize(nr, nc) ==
    /\ nr \in 1..MaxRows /\ nc \in 1..MaxCols
    /\ rows' = nr
    /\ cols' = nc
    /\ cursorRow' = IF Mode = "cursoroob" THEN cursorRow ELSE Min(cursorRow, nr - 1)
    /\ cursorCol' = IF Mode = "cursoroob" THEN cursorCol ELSE Min(cursorCol, nc - 1)
    /\ savedRow' = Min(savedRow, nr - 1)
    /\ savedCol' = Min(savedCol, nc - 1)
    \* A same-size resize is a no-op in core/rescue/grid.cpp (Grid::resize returns early):
    \* a repeated configure event must not drop a pending autowrap.
    /\ pendingWrap' = IF nr = rows /\ nc = cols THEN pendingWrap ELSE FALSE
    /\ viewOffset' = IF screen = "alt" THEN 0 ELSE Min(viewOffset, scrollback)
    /\ UNCHANGED <<mode, trigger, screen, scrollback, ptyOpen, goodBuildReady, oscState, oscBytes, chordLeaked>>

OscChunk ==
    /\ mode = "rescue"
    /\ IF Mode = "oscunbounded" THEN
           /\ oscBytes' = oscBytes + 1
           /\ oscState' = "osc"
       ELSE IF oscBytes < MaxOsc THEN
           /\ oscBytes' = oscBytes + 1
           /\ oscState' = "osc"
       ELSE
           /\ oscBytes' = oscBytes
           /\ oscState' = "osc_truncated"
    /\ UNCHANGED <<mode, trigger, screen, rows, cols, scrollback, viewOffset, cursorRow, cursorCol,
                   savedRow, savedCol, pendingWrap, ptyOpen, goodBuildReady, chordLeaked>>

OscTerminate ==
    /\ mode = "rescue"
    /\ oscState \in {"osc", "osc_truncated"}
    /\ oscState' = "ground"
    /\ oscBytes' = 0
    /\ UNCHANGED <<mode, trigger, screen, rows, cols, scrollback, viewOffset, cursorRow, cursorCol,
                   savedRow, savedCol, pendingWrap, ptyOpen, goodBuildReady, chordLeaked>>

Next ==
    \/ ActivateByChord
    \/ ActivateNoGoodBuild
    \/ ActivateCrashLoop
    \/ AppRecovered
    \/ RecoverToApp
    \/ ToggleCloseByChord
    \/ ChordWhileAppFault
    \/ RouteInput
    \/ FeedChar
    \/ FeedNewline
    \/ EnterAlt
    \/ LeaveAlt
    \/ ScrollViewUp
    \/ ScrollViewDown
    \/ \E r \in 1..MaxRows, c \in 1..MaxCols : Resize(r, c)
    \/ OscChunk
    \/ OscTerminate

CloseRescue == RecoverToApp \/ ToggleCloseByChord
Spec == Init /\ [][Next]_vars /\ WF_vars(CloseRescue)

TypeOK ==
    /\ mode \in {"app", "rescue"}
    /\ trigger \in {"none", "chord", "no_good_build", "crash_loop"}
    /\ screen \in {"main", "alt"}
    /\ rows \in 1..MaxRows
    /\ cols \in 1..MaxCols
    /\ oscState \in {"ground", "osc", "osc_truncated"}
    /\ ptyOpen \in BOOLEAN
    /\ goodBuildReady \in BOOLEAN
    /\ pendingWrap \in BOOLEAN
    /\ chordLeaked \in BOOLEAN

ChordNeverLeaks == ~chordLeaked
CursorInBounds == cursorRow >= 0 /\ cursorRow < rows /\ cursorCol >= 0 /\ cursorCol < cols
ScrollbackBounded == scrollback >= 0 /\ scrollback <= MaxScrollback
ViewOffsetValid == viewOffset >= 0 /\ viewOffset <= scrollback /\ (screen = "alt" => viewOffset = 0)
OscBounded == oscBytes >= 0 /\ oscBytes <= MaxOsc /\ (oscState = "ground" => oscBytes = 0)
PtyOnlyInRescue == ptyOpen => (mode = "rescue")
NoReturnWithoutGoodBuild == (~goodBuildReady /\ trigger \in {"no_good_build", "crash_loop"}) => (mode = "rescue")
TriggerMatchesMode == (mode = "app") <=> (trigger = "none")

RescueSafety ==
    /\ TypeOK
    /\ ChordNeverLeaks
    /\ CursorInBounds
    /\ ScrollbackBounded
    /\ ViewOffsetValid
    /\ OscBounded
    /\ PtyOnlyInRescue
    /\ NoReturnWithoutGoodBuild
    /\ TriggerMatchesMode

CanRecover == []((mode = "rescue" /\ goodBuildReady) => <> (mode = "app" \/ ~goodBuildReady))
=============================================================================
