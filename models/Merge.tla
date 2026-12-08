------------------------------- MODULE Merge -------------------------------
(***************************************************************************)
(* /merge (docs/merge.md; Glenn, 2026-12-08: "just want to merge them    *)
(* all"): every session of one AI made one. The merge is a state machine *)
(* (src/sync/merge.h Run), carried out by the hub (src/sync/hub_merge.cpp)*)
(* and kept in the store, so a restart takes it up again.                 *)
(*                                                                         *)
(*   waiting     the new session is made with its bubble; each session    *)
(*               whose live work has ended is archived, and a busy one is *)
(*               waited for, never stopped                                *)
(*   compacting  every session is archived: the ONE summary pass runs     *)
(*   done        its answer opened the merged session                     *)
(*   failed      the merge said why, and every session it archived (and   *)
(*               every one the person archived meanwhile) came back       *)
(*                                                                         *)
(* /close all is the same machine with `fresh` (Glenn, 2026-12-08:       *)
(* "clears all sessions for the current AI", then named "/close all"):    *)
(* once every session is archived it is done, with no summary pass and no *)
(* opening; the fresh session it made, with its "Closed all" bubble,      *)
(* stands. Until a merge's opening went out, what the person sends to the *)
(* new session waits (Hold), so the AI never starts a turn there with no  *)
(* context. Merges follow one another (Again).                            *)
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
(*   nohold     a prompt to the new session starts its turn before the    *)
(*              opening (NoTurnBeforeOpening)                              *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS N,            \* the sessions merged, 1..N
          MaxBegins,    \* turns begun in a session not yet archived (a queued prompt taken), in all
          MaxRestarts,  \* server restarts, in all
          MaxMerges,    \* merges, one after another
          Fault

Sources == 1..N
Phases == {"none", "waiting", "compacting", "done", "failed"}

VARIABLES fresh,     \* /close all (TRUE) or /merge (FALSE)
          phase,     \* the merge's phase ("none" before the command)
          busy,      \* the sessions whose live turn runs now
          archived,  \* the sessions archived (by the merge, or by the person meanwhile)
          passes,    \* summary passes started in this server's life
          opened,    \* the merged session was sent its opening
          early,     \* the new session started a turn before its opening
          begins, restarts, merges

vars == <<fresh, phase, busy, archived, passes, opened, early, begins, restarts, merges>>

Init == /\ fresh \in BOOLEAN /\ phase = "none" /\ busy \in SUBSET Sources /\ archived = {} /\ passes = 0
        /\ opened = FALSE /\ early = FALSE /\ begins = 0 /\ restarts = 0 /\ merges = 1

\* The hub's pass (Run::tick): each session not busy is archived; once all are, the one summary pass starts, or a
\* /close all is done.
TickBody ==
    LET next == IF Fault = "killbusy" THEN Sources ELSE archived \cup (Sources \ busy)
    IN /\ archived' = next
       /\ IF next = Sources /\ fresh
          THEN /\ phase' = "done"
               /\ passes' = IF Fault = "closepass" THEN passes + 1 ELSE passes
          ELSE IF next = Sources \/ (Fault = "early" /\ next # {})
          THEN phase' = "compacting" /\ passes' = passes + 1
          ELSE phase' = "waiting" /\ UNCHANGED passes
       /\ UNCHANGED <<fresh, busy, opened, early, begins, restarts, merges>>

\* The person types /merge or /close all: the new session is made, and the first tick runs at once.
Start == phase = "none" /\ TickBody

Tick == \/ phase = "waiting" /\ TickBody
        \/ /\ phase = "compacting" /\ Fault = "twice" /\ passes' = passes + 1
           /\ UNCHANGED <<fresh, phase, busy, archived, opened, early, begins, restarts, merges>>

\* A session's live turn ends.
End(s) == /\ s \in busy
          /\ busy' = busy \ {s}
          /\ UNCHANGED <<fresh, phase, archived, passes, opened, early, begins, restarts, merges>>

\* A session not archived starts a turn (the person's prompt, a queued one).
Begin(s) == /\ s \notin busy /\ s \notin archived /\ begins < MaxBegins
            /\ busy' = busy \cup {s} /\ begins' = begins + 1
            /\ UNCHANGED <<fresh, phase, archived, passes, opened, early, restarts, merges>>

\* The person archives a session themselves while the merge waits (Command-W): it counts as archived, its turn ended.
Gone(s) == /\ phase = "waiting" /\ s \notin archived
           /\ archived' = archived \cup {s} /\ busy' = busy \ {s}
           /\ UNCHANGED <<fresh, phase, passes, opened, early, begins, restarts, merges>>

\* The person sends to the new session before its opening: it waits, and no turn starts there.
Hold == /\ phase \in {"waiting", "compacting"} /\ ~fresh
        /\ early' = (Fault = "nohold")
        /\ UNCHANGED <<fresh, phase, busy, archived, passes, opened, begins, restarts, merges>>

\* The pass answered with text: the merged session is sent its opening.
Opened == /\ phase = "compacting"
          /\ phase' = "done" /\ opened' = TRUE
          /\ UNCHANGED <<fresh, busy, archived, passes, early, begins, restarts, merges>>

\* The merge fails (the pass went down or answered nothing, the opening could not go, the new session was closed):
\* every session archived comes back.
Fail == /\ phase \in {"waiting", "compacting"}
        /\ phase' = "failed"
        /\ archived' = IF Fault = "norestore" THEN archived ELSE {}
        /\ UNCHANGED <<fresh, busy, passes, opened, early, begins, restarts, merges>>

\* The server stops and starts again mid-merge: taken up from the store, a running pass started again.
Restart == /\ phase \in {"waiting", "compacting"} /\ restarts < MaxRestarts
           /\ phase' = "waiting" /\ passes' = 0 /\ restarts' = restarts + 1
           /\ UNCHANGED <<fresh, busy, archived, opened, early, begins, merges>>

\* Another merge, of the AI's sessions as they are then.
Again == /\ phase \in {"done", "failed"} /\ merges < MaxMerges
         /\ phase' = "none" /\ archived' = {} /\ busy' \in SUBSET Sources /\ fresh' \in BOOLEAN
         /\ passes' = 0 /\ opened' = FALSE /\ early' = FALSE /\ merges' = merges + 1
         /\ UNCHANGED <<begins, restarts>>

Next == Start \/ Tick \/ Hold \/ Opened \/ Fail \/ Restart \/ Again
        \/ \E s \in Sources : End(s) \/ Begin(s) \/ Gone(s)

Spec == Init /\ [][Next]_vars

(* ---- the properties ---- *)

TypeOK == /\ fresh \in BOOLEAN /\ phase \in Phases /\ busy \subseteq Sources /\ archived \subseteq Sources
          /\ passes \in Nat /\ opened \in BOOLEAN /\ early \in BOOLEAN

\* Busy tabs never block it and nothing is killed: a session is archived only once its live turn has ended.
NothingKilled == archived \cap busy = {}

\* The one summary pass reads every session: it starts only once every one is archived, and they stay so when done.
CompactAfterAll == phase \in {"compacting", "done"} => archived = Sources

\* ONE summary pass, never one per session (Glenn: "not n separate summaries, then merged"): at most one per server life.
OnePass == passes <= 1

\* /close all carries no summary: no pass, ever.
NoPassForCloseAll == fresh => passes = 0

\* The opening goes out exactly when a merge is done, and never for /close all.
OpenedOnlyDone == opened <=> (phase = "done" /\ ~fresh)

\* The new session never starts a turn before its opening.
NoTurnBeforeOpening == ~early

\* A failed merge gives every session back.
FailedRestored == phase = "failed" => archived = {}

Safety == TypeOK /\ NothingKilled /\ CompactAfterAll /\ OnePass /\ NoPassForCloseAll /\ OpenedOnlyDone
          /\ NoTurnBeforeOpening /\ FailedRestored
=============================================================================
