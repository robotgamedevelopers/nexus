------------------------ MODULE AppClientLockTrace -------------------------
(* Real model-stepping trace binding for AppClientLock (app/window/tests/window_walk.cpp).
   Every recorded C++ step advances AppClientLock's actual state machine (no silent-skip
   IF ENABLED traps), and Matches compares AppClientLock's state variables against the
   real observed state of ClientLock, WidgetRenderer, and UiAudioEngine. *)
EXTENDS AppClientLock, Sequences, AppClientLockTraceData

VARIABLE cursor

allVars == <<cursor, vars>>

Step(r) ==
    CASE r.op = "prompt"   -> Prompt
      [] r.op = "answer"   -> Answer(r.n, r.ans)
      [] r.op = "relock"   -> Relock(r.reason)
      [] r.op = "tick"     -> Tick(r.dt)
      [] r.op = "input"    -> Input
      [] r.op = "frame"    -> Frame
      [] r.op = "starlark" -> StarlarkAttempt
      [] OTHER             -> FALSE

TraceInit ==
    /\ Init
    /\ cursor = 0

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED allVars

TraceSpec == TraceInit /\ [][TraceNext]_allVars

Matches == cursor > 0 =>
    LET r == Trace[cursor] IN
    /\ state = r.state
    /\ attempt = r.attempt
    /\ frameDrew = r.frameDrew
    /\ inputDelivered = r.inputDelivered
    /\ starlarkRefused = r.starlarkRefused
    /\ (~r.audioPlayed \/ state = "unlocked")

ObservedContentOnlyUnlocked == cursor > 0 =>
    (Trace[cursor].frameDrew => Trace[cursor].state = "unlocked")
=============================================================================
