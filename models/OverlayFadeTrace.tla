------------------------------ MODULE OverlayFadeTrace ------------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the real overlay fade      *)
(* (src/overlay_fade.h) is a behaviour of OverlayFade.tla. The trace is    *)
(* written by tests/model/overlay_fade_walk.cpp (a seeded random walk) as  *)
(* OverlayFadeTraceData.tla beside this module. Each record names the     *)
(* operation (and a step's k) and the fade's state after it. Each step is *)
(* the spec's; a step that the spec does not take to the code's state is a *)
(* deadlock. TraceMatches holds on every state, and the model's           *)
(* invariants are checked on the trace.                                    *)
(*                                                                         *)
(* The seam: the walk plays main.cpp's calls and the frames' times; the    *)
(* fade's own code runs as it is.                                          *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, OverlayFadeTraceData

VARIABLES phase, p, last, i

Q == INSTANCE OverlayFade WITH N <- TraceN, Restart <- FALSE

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "in"   -> Q!FadeIn
      [] r.op = "out"  -> Q!FadeOut
      [] r.op = "step" -> Q!Step(r.k)
      [] r.op = "hide" -> Q!Hide
      [] OTHER         -> FALSE

\* The code's state after record i - 1 (none before the first).
TraceMatches == i > 1 => (phase = Trace[i - 1].phase /\ p = Trace[i - 1].p)

traceVars == <<phase, p, last, i>>

TraceInit == Q!Init /\ i = 1

\* The spec's step, ending in the code's state: one that does not is a deadlock. FadeIn and FadeOut are the spec's only
\* when they are enabled; the code's do nothing otherwise, which the spec takes as a stutter.
TraceNext ==
    /\ i <= Len(Trace)
    /\ \/ Step(Trace[i])
       \/ /\ Trace[i].op \in {"in", "out"}
          /\ ~ENABLED Step(Trace[i])
          /\ UNCHANGED <<phase, p, last>>
    /\ phase' = Trace[i].phase
    /\ p' = Trace[i].p
    /\ i' = i + 1

\* the end of the trace: stutter, so that a trace read to its end is no deadlock
Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

TypeOK == Q!TypeOK
ShownIsWhole == Q!ShownIsWhole
HiddenIsClear == Q!HiddenIsClear
=============================================================================
