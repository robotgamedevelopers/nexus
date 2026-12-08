------------------------------- MODULE Merge -------------------------------
(***************************************************************************)
(* /merge (docs/merge.md; Glenn, 2026-12-08: "just want to merge them    *)
(* all"): every session of one AI made one. The merge is a state machine *)
(* (src/sync/merge.h Run), carried out by the hub (src/sync/hub_merge.cpp)*)
(*                                                                         *)
(*   waiting     the merged session is made with its "Merging" bubble;    *)
(*               each session whose live turn has ended is archived, and  *)
(*               a busy one is waited for, never stopped                  *)
(*   compacting  every session is archived: the ONE summary pass runs     *)
(*   done        its answer opened the merged session                     *)
(*   failed      the merge said why in the merged session, and every      *)
(*               session it archived was loaded back                      *)
(*                                                                         *)
(* A server restart mid-merge takes it up again from the bubble: what was *)
(* archived stays archived, and a pass that was running starts again,     *)
(* once in the new server's life.                                         *)
(*                                                                         *)
(* /close all is the same machine with `fresh` (Glenn, 2026-12-08:       *)
(* "clears all sessions for the current AI", then named "/close all"):    *)
(* once every session is archived it is done, with no summary pass; the  *)
(* fresh session it made, with its "Closed all" bubble, stands.          *)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness (none for the spec):  *)
(*   killbusy   a tick archives a session whose turn still runs            *)
(*              (NothingKilled)                                            *)
(*   early      the pass starts before every session is archived           *)
(*              (CompactAfterAll)                                          *)
(*   norestore  a failure leaves the archived sessions archived            *)
(*              (FailedRestored)                                           *)
(*   twice      a tick while the pass runs starts a second (OnePass)       *)
(*   closepass  /close all runs a summary pass (NoPassForCloseAll)         *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS N,            \* the sessions merged, 1..N
          MaxBegins,    \* turns begun in a session not yet archived (a queued prompt taken), in all
          MaxRestarts,  \* server restarts, in all
          Fault

Sources == 1..N
Phases == {"none", "waiting", "compacting", "done", "failed"}

VARIABLES fresh,     \* /close all (TRUE) or /merge (FALSE)
          phase,     \* the merge's phase ("none" before /merge)
          busy,      \* the sessions whose live turn (or child agents) runs now
          archived,  \* the sessions the merge has archived
          passes,    \* summary passes started in this server's life
          opened,    \* the merged session was opened with the summary
          begins, restarts

vars == <<fresh, phase, busy, archived, passes, opened, begins, restarts>>

Init == /\ fresh \in BOOLEAN /\ phase = "none" /\ busy \in SUBSET Sources /\ archived = {} /\ passes = 0 /\ opened = FALSE
        /\ begins = 0 /\ restarts = 0

\* The person types /merge: the merged session is made; nothing is archived yet (the first tick does it).
Start == /\ phase = "none"
         /\ phase' = "waiting"
         /\ UNCHANGED <<fresh, busy, archived, passes, opened, begins, restarts>>

\* A session's live turn ends (its AI answered, or its driver went down: merged as it stands).
End(s) == /\ s \in busy
          /\ busy' = busy \ {s}
          /\ UNCHANGED <<fresh, phase, archived, passes, opened, begins, restarts>>

\* A session not archived starts a turn again (a prompt queued in it is taken at its turn's end).
Begin(s) == /\ s \notin busy /\ s \notin archived /\ begins < MaxBegins
            /\ busy' = busy \cup {s} /\ begins' = begins + 1
            /\ UNCHANGED <<fresh, phase, archived, passes, opened, restarts>>

\* The hub's pass (Run::tick): each session not busy is archived; once all are, the one summary pass starts.
Tick == /\ phase \in {"waiting", "compacting"}
        /\ IF phase = "waiting"
           THEN LET next == IF Fault = "killbusy" THEN Sources ELSE archived \cup (Sources \ busy)
                IN /\ archived' = next
                   /\ IF next = Sources /\ fresh
                      THEN /\ phase' = "done" /\ opened' = TRUE
                           /\ passes' = IF Fault = "closepass" THEN passes + 1 ELSE passes
                      ELSE IF next = Sources \/ (Fault = "early" /\ next # {})
                      THEN phase' = "compacting" /\ passes' = passes + 1 /\ UNCHANGED opened
                      ELSE UNCHANGED <<phase, passes, opened>>
           ELSE /\ Fault = "twice" /\ passes' = passes + 1
                /\ UNCHANGED <<phase, archived, opened>>
        /\ UNCHANGED <<fresh, busy, begins, restarts>>

\* The pass answered with text: the merged session opens with it.
Opened == /\ phase = "compacting"
          /\ phase' = "done" /\ opened' = TRUE
          /\ UNCHANGED <<fresh, busy, archived, passes, begins, restarts>>

\* The merge fails (the pass went down or answered nothing, a step was refused, the merged session was closed): every
\* session it archived is loaded back.
Fail == /\ phase \in {"waiting", "compacting"}
        /\ phase' = "failed"
        /\ archived' = IF Fault = "norestore" THEN archived ELSE {}
        /\ UNCHANGED <<fresh, busy, passes, opened, begins, restarts>>

\* The server stops and starts again mid-merge: a running pass is started again (a new life counts its own passes).
Restart == /\ phase \in {"waiting", "compacting"} /\ restarts < MaxRestarts
           /\ phase' = "waiting" /\ passes' = 0 /\ restarts' = restarts + 1
           /\ UNCHANGED <<fresh, busy, archived, opened, begins>>

Next == Start \/ Tick \/ Opened \/ Fail \/ Restart \/ \E s \in Sources : End(s) \/ Begin(s)

Spec == Init /\ [][Next]_vars

(* ---- the properties ---- *)

TypeOK == /\ fresh \in BOOLEAN /\ phase \in Phases /\ busy \subseteq Sources /\ archived \subseteq Sources
          /\ passes \in Nat /\ opened \in BOOLEAN

\* Busy tabs never block it and nothing is killed: a session is archived only once its live turn has ended.
NothingKilled == archived \cap busy = {}

\* The one summary pass reads every session: it starts only once every one is archived, and they stay so when done.
CompactAfterAll == phase \in {"compacting", "done"} => archived = Sources

\* ONE summary pass, never one per session (Glenn: "not n separate summaries, then merged"): at most one per server life.
OnePass == passes <= 1

\* /close all carries no summary: no pass, ever.
NoPassForCloseAll == fresh => passes = 0

\* The merged session opens with the summary (or /close all's fresh one stands) only when it is done.
OpenedOnlyDone == opened <=> phase = "done"

\* A failed merge gives every session back.
FailedRestored == phase = "failed" => archived = {}

Safety == TypeOK /\ NothingKilled /\ CompactAfterAll /\ OnePass /\ NoPassForCloseAll /\ OpenedOnlyDone /\ FailedRestored
=============================================================================
