------------------------------- MODULE Merge -------------------------------
(***************************************************************************)
(* /merge (docs/merge.md; Glenn, 2026-12-08: "just want to merge them    *)
(* all"): every session of one AI made one. The merge is a state machine *)
(* (src/sync/merge.h Run), carried out by the hub (src/sync/hub_merge.cpp)*)
(* and kept in the store, so a restart takes it up again.                 *)
(*                                                                         *)
(*   waiting     the new session is made with its bubble; every session   *)
(*               is archived, a busy one stopped first (its turn, child   *)
(*               agents and background work, and its queue dropped: the   *)
(*               blank slate's per-session stop, /merge's, /close all's), *)
(*               never waited for (Glenn, 2026-12-09: "you have to first  *)
(*               actualyl stop the sessions and anything they're running  *)
(*               ... you can' tjust wait"; 2026-12-10: "Yes it should     *)
(*               stop."; "when the user says do it, we do it."; and, of   *)
(*               /close all: "Make /close all do the same thing as        *)
(*               /close. Close is a disruptive option."). It waits only   *)
(*               while the person keeps the new session archived and a    *)
(*               session's held messages must move to it.                 *)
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
(* context. Merges follow one another (Again). A session the merge         *)
(* archived that the person loads back (Command-L) leaves the merge, even *)
(* across a restart. Messages held for a session it archives move to the *)
(* new session, and are neither waited on nor lost; a failure gives them  *)
(* back. A move is two steps (the copy, then the mark that it moved): a   *)
(* crash between them (CrashMove) is settled by the restart, never a      *)
(* message held twice. A merge whose every session was loaded back fails.*)
(*                                                                         *)
(* Fault names a planted bug for a reversed witness (none for the spec):  *)
(*   nostop     a tick archives a busy session without stopping it        *)
(*              (StoppedBeforeArchived)                                    *)
(*   wait       a tick waits for a busy session, as the 12-08 design did  *)
(*              (BusyNeverWaited; WaitingEnds, under fairness)             *)
(*   closewait  /close all's tick waits for a busy session, as it did     *)
(*              until 2026-12-10 (BusyNeverWaited)                         *)
(*   heldrun    a tick leaves a busy session running while its archive    *)
(*              waits for its held messages (BusyStopped, from            *)
(*              HeldWaitInit: WMergeHeldRun; such a tick changes nothing, *)
(*              a stutter no action property sees)                        *)
(*                                                                         *)
(* A session's child agents and background programs are not state here:  *)
(* `busy` is its work as one. That the stop ends them, and the archive's  *)
(* driver end with them, is checked by tests/sync/merge_test.cpp          *)
(* (hub_stops_a_busy_source: a turn, a child and a background job) and    *)
(* tests/server/merge_functional.py (closeall: the job ends with its      *)
(* session); the driver's end itself by models/DriverEnd.tla. File jobs   *)
(* (nexus's, not the driver's) run to their end, as with a single /close. *)
(*   early      the pass starts before every session is archived (a busy   *)
(*              one left to its turn)  (CompactAfterAll)                   *)
(*   norestore  a failure leaves the archived sessions archived            *)
(*              (FailedRestored)                                           *)
(*   twice      a tick while the pass runs starts a second (OnePass)       *)
(*   closepass  /close all runs a summary pass (NoPassForCloseAll)         *)
(*   nohold     a prompt to the new session starts its turn before the    *)
(*              opening (NoTurnBeforeOpening)                              *)
(*   rearchive  a tick archives again a session the person loaded back    *)
(*              (LoadedBackStays)                                          *)
(*   dropmail   a session archived with messages held for it loses them    *)
(*              (MailKept)                                                 *)
(*   nodedupe   a restart after a crash between a move's two steps leaves  *)
(*              the message held in both sessions (NoDoubleMail)          *)
(*   revive     the person archiving the summary pass's session fails     *)
(*              the merge, and its archived sessions come back            *)
(*              (PassArchivedRevivesNothing)                              *)
(*   forget     a restart loses which work the merge stopped and the      *)
(*              queue /merge's stop dropped, as the hub's memory did      *)
(*              before the stop's record (FailedGivesBack)                *)
(*   clearkeeps /clear leaves the queue the stop dropped owed, so a later  *)
(*              failure queues again what the clear took (FailedGivesBack)*)
(*                                                                         *)
(* A failure's give-back is one step here (Fail). In the code it is a     *)
(* step per prompt after the mark that the failure began, and a crash or  *)
(* a refused step between them leaves the rest owed until the next start  *)
(* finishes it (Hub::mergeRequeue, resumeMerges): that loop is not this   *)
(* model's, and tests/sync/merge_test.cpp checks it                       *)
(* (hub_give_back_cut_short_finishes_after_a_restart).                    *)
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
          back,      \* the sessions the merge archived that the person loaded back
          heldIn,    \* the sessions holding messages for the AI (only the first, where messages go)
          heldMade,  \* the new session holds messages moved to it
          mails,     \* messages held in this merge
          movedFrom, \* the sessions whose messages moved to the new session
          crashed,   \* the server stopped between a move's two steps (only a restart follows)
          madeArchived, \* the new session is archived (the person's Command-W): the merge goes on in it
          pending,   \* the merge is done while its new session is archived: its opening waits for it to be loaded
          cleared,   \* /clear in the new session turned the merge into /close all
          passArchived, \* the person archived the summary pass's session before it answered
          stopped,   \* the sessions whose work the merge stopped, owed back on failure (a ghost; /clear takes it)
          kept,      \* what of it the hub can give back: the stop's record, in the stop's own step
          told,      \* the sessions a failure gave back to (named, their dropped queue queued again)
          begins, restarts, merges

vars == <<fresh, phase, busy, archived, passes, opened, early, back, heldIn, heldMade, mails, movedFrom, crashed,
          madeArchived, pending, cleared, passArchived, stopped, kept, told, begins, restarts, merges>>
dropVars == <<stopped, kept, told>>
newVars == <<madeArchived, pending, cleared, passArchived>>
mailVars == <<back, heldIn, heldMade, mails, movedFrom, crashed>>

Init == /\ fresh \in BOOLEAN /\ phase = "none" /\ busy \in SUBSET Sources /\ archived = {} /\ passes = 0
        /\ opened = FALSE /\ early = FALSE /\ back = {} /\ heldIn = {} /\ heldMade = FALSE /\ mails = 0
        /\ movedFrom = {} /\ crashed = FALSE /\ madeArchived = FALSE /\ pending = FALSE /\ cleared = FALSE
        /\ passArchived = FALSE /\ stopped = {} /\ kept = {} /\ told = {} /\ begins = 0 /\ restarts = 0 /\ merges = 1

\* The hub's pass (Run::tick): every session is archived, a busy one stopped first, its turn, child agents and background
\* work ended, its queue dropped (Hub::blankSession, the blank slate's stop, for /merge and /close all alike: the
\* coordinator, 2026-12-10, superseding #1293's plain stop for /close all; the model does not track the queue). Once all are, the
\* one summary pass starts, or a /close all is done. A session holding messages waits while the new session is
\* archived: they move to it, which takes none archived.
TickBody ==
    LET held == IF madeArchived THEN heldIn ELSE {}
        oldWait == Fault \in {"wait", "early"} \/ (Fault = "closewait" /\ fresh)
        waits == IF oldWait THEN busy ELSE {}
        next == IF Fault = "rearchive" THEN archived \cup (Sources \ waits)
                ELSE archived \cup (((Sources \ waits) \ back) \ held)
        done == next \cup back = Sources
        \* the stop: the work of every session in the merge has ended, archived now or not (one whose archive waits for its
        \* held messages is stopped all the same: only the archive waits)
        busyNext == IF oldWait \/ Fault = "nostop" THEN busy
                    ELSE IF Fault = "heldrun" THEN busy \ next
                    ELSE busy \ (next \cup (Sources \ back))
    IN /\ archived' = next
       /\ busy' = busyNext
       \* what it stopped (and /merge's stop dropped) is recorded in the stop's own step
       /\ stopped' = stopped \cup (busy \ busyNext) /\ kept' = kept \cup (busy \ busyNext)
       /\ told' = IF done /\ ~fresh /\ next = {} THEN kept ELSE told
       /\ back' = back
       \* the messages held for the sessions archived now move to the new session; a merge that fails here (every
       \* session loaded back) gives back what moved before, as Fail does
       /\ IF done /\ ~fresh /\ next = {}
          THEN /\ heldIn' = heldIn \cup movedFrom /\ heldMade' = FALSE /\ movedFrom' = {}
          ELSE /\ heldIn' = heldIn \ next
               /\ heldMade' = (heldMade \/ (Fault # "dropmail" /\ heldIn \cap next # {}))
               /\ movedFrom' = IF Fault = "dropmail" THEN movedFrom ELSE movedFrom \cup (heldIn \cap next)
       /\ UNCHANGED <<mails, crashed>>
       /\ IF done /\ ~fresh /\ next = {}
          THEN phase' = "failed" /\ UNCHANGED passes    \* every session loaded back: nothing to merge
          ELSE IF done /\ fresh
          THEN /\ phase' = "done"
               /\ passes' = IF Fault = "closepass" THEN passes + 1 ELSE passes
          ELSE IF done \/ (Fault = "early" /\ next # {})
          THEN phase' = "compacting" /\ passes' = passes + 1
          ELSE phase' = "waiting" /\ UNCHANGED passes
       /\ UNCHANGED <<fresh, opened, early, begins, restarts, merges>> /\ UNCHANGED newVars

\* The person types /merge or /close all: the new session is made, and the first tick runs at once.
Start == phase = "none" /\ TickBody

Tick == \/ phase = "waiting" /\ TickBody
        \/ /\ phase = "compacting" /\ Fault = "twice" /\ passes' = passes + 1
           /\ UNCHANGED <<fresh, phase, busy, archived, opened, early, begins, restarts, merges>> /\ UNCHANGED mailVars /\ UNCHANGED newVars
           /\ UNCHANGED dropVars

\* A session's live turn ends.
End(s) == /\ s \in busy
          /\ busy' = busy \ {s}
          /\ UNCHANGED <<fresh, phase, archived, passes, opened, early, begins, restarts, merges>> /\ UNCHANGED mailVars /\ UNCHANGED newVars
          /\ UNCHANGED dropVars

\* A session not archived starts a turn (the person's prompt, a queued one).
Begin(s) == /\ s \notin busy /\ s \notin archived /\ begins < MaxBegins
            /\ busy' = busy \cup {s} /\ begins' = begins + 1
            /\ UNCHANGED <<fresh, phase, archived, passes, opened, early, restarts, merges>> /\ UNCHANGED mailVars /\ UNCHANGED newVars
            /\ UNCHANGED dropVars

\* The person archives a session themselves while the merge waits (Command-W): it counts as archived, its turn ended.
Gone(s) == /\ phase = "waiting" /\ s \notin archived /\ s \notin back /\ s \notin heldIn
           /\ archived' = archived \cup {s} /\ busy' = busy \ {s}
           /\ UNCHANGED <<fresh, phase, passes, opened, early, begins, restarts, merges>> /\ UNCHANGED mailVars /\ UNCHANGED newVars
           /\ UNCHANGED dropVars

\* The person loads back a session the merge archived (Command-L) while it runs: out of the merge for good.
LoadBack(s) == /\ phase \in {"waiting", "compacting"} /\ s \in archived
               /\ archived' = archived \ {s} /\ back' = back \cup {s}
               /\ UNCHANGED <<fresh, phase, busy, passes, opened, early, heldIn, heldMade, mails, movedFrom, crashed, begins,
                              restarts, merges>> /\ UNCHANGED newVars
               /\ UNCHANGED dropVars

\* Another AI's message to the AI waits in its first session (the AI is off duty, say), before that session is archived.
MailHeld == /\ phase \in {"none", "waiting"} /\ 1 \notin archived /\ 1 \notin back /\ 1 \notin movedFrom /\ mails < 2
            /\ heldIn' = heldIn \cup {1} /\ mails' = mails + 1
            /\ UNCHANGED <<fresh, phase, busy, archived, passes, opened, early, back, heldMade, movedFrom, crashed, begins,
                           restarts, merges>> /\ UNCHANGED newVars
            /\ UNCHANGED dropVars

\* The person sends to the new session before its opening: it waits, and no turn starts there.
Hold == /\ phase \in {"waiting", "compacting"} /\ ~fresh /\ ~madeArchived
        /\ early' = (Fault = "nohold")
        /\ UNCHANGED <<fresh, phase, busy, archived, passes, opened, begins, restarts, merges>> /\ UNCHANGED mailVars /\ UNCHANGED newVars
        /\ UNCHANGED dropVars

\* The pass answered with text: the merged session is sent its opening.
Opened == /\ phase = "compacting"
          /\ phase' = "done"
          \* its opening goes now, or, the new session archived, once it is loaded back (LoadNew)
          /\ opened' = ~madeArchived /\ pending' = madeArchived
          /\ UNCHANGED <<fresh, busy, archived, passes, early, begins, restarts, merges, madeArchived, cleared, passArchived>>
          /\ UNCHANGED mailVars
          /\ UNCHANGED dropVars

\* The person archives the new session (Command-W) while the merge runs: archived like any tab, the merge goes on in
\* it (Glenn, 2026-12-08), nothing restored.
ArchiveNew == /\ phase \in {"waiting", "compacting"} /\ ~madeArchived
              /\ madeArchived' = TRUE
              /\ UNCHANGED <<fresh, phase, busy, archived, passes, opened, early, begins, restarts, merges, pending, cleared,
                             passArchived>>
              /\ UNCHANGED mailVars
              /\ UNCHANGED dropVars

\* The person loads the new session back (Command-L): an opening that waited for it goes now.
LoadNew == /\ madeArchived
           /\ madeArchived' = FALSE /\ pending' = FALSE /\ opened' = (opened \/ pending)
           /\ UNCHANGED <<fresh, phase, busy, archived, passes, early, begins, restarts, merges, cleared, passArchived>>
           /\ UNCHANGED mailVars
           /\ UNCHANGED dropVars

\* /clear in the new session before its opening (Glenn, 2026-12-08: "/clear doesn't cancel the merge. it clears the
\* current session, and all the sessions that are merging are archived."): the merge goes on as /close all, with no
\* summary: a pass running is dropped and, every session archived already, it is done; nothing is restored.
ClearMerge == /\ phase \in {"waiting", "compacting"} /\ ~fresh /\ ~madeArchived
              /\ fresh' = TRUE /\ cleared' = TRUE
              /\ phase' = IF phase = "compacting" THEN "done" ELSE "waiting"
              /\ UNCHANGED <<busy, archived, passes, opened, early, begins, restarts, merges, madeArchived, pending,
                             passArchived>>
              /\ UNCHANGED mailVars
              \* the queue the stops dropped goes with the clear, in every phase: nothing is owed back
              /\ stopped' = {} /\ kept' = (IF Fault = "clearkeeps" THEN kept ELSE {}) /\ UNCHANGED told

\* The person archives the summary pass's session (Command-W from the session menu) before it answered: no real error
\* (docs/merge.md 7), so the merge ends with no summary and nothing archived comes back; Command-L alone loads one
\* (Glenn, 2026-12-09: "when I closed them ... they came back individually").
ArchivePass == /\ phase = "compacting" /\ ~fresh
               /\ passArchived' = TRUE
               /\ IF Fault = "revive"
                  THEN /\ phase' = "failed" /\ archived' = {} /\ told' = kept
                       /\ heldIn' = heldIn \cup movedFrom /\ heldMade' = FALSE /\ movedFrom' = {}
                       /\ UNCHANGED <<back, mails, crashed>>
                  ELSE phase' = "done" /\ UNCHANGED archived /\ UNCHANGED mailVars /\ UNCHANGED told
               /\ UNCHANGED <<stopped, kept>>
               \* ended as /clear ends it (Run::makeFresh): no summary, no opening
               /\ fresh' = TRUE /\ cleared' = TRUE
               /\ UNCHANGED <<busy, passes, opened, early, begins, restarts, merges, madeArchived, pending>>

\* The merge fails (the pass went down or answered nothing, the opening could not go, the new session was closed):
\* every session archived comes back; the work it stopped is named, and the queue /merge's stop dropped queued again.
Fail == /\ phase \in {"waiting", "compacting"}
        /\ phase' = "failed"
        /\ archived' = IF Fault = "norestore" THEN archived ELSE {}
        /\ told' = kept /\ UNCHANGED <<stopped, kept>>
        /\ heldIn' = heldIn \cup movedFrom /\ heldMade' = FALSE /\ movedFrom' = {}
        /\ UNCHANGED <<fresh, busy, passes, opened, early, begins, restarts, merges, back, mails, crashed>> /\ UNCHANGED newVars

\* The server stops between the two steps of moving the first session's held message, in the tick that archives it
\* (the command's own first tick, or a later one): the copy is in the new session, the
\* mark that it moved is not, and the source is not archived yet; the merge's record says it waits.
CrashMove == /\ phase \in {"none", "waiting"} /\ 1 \in heldIn /\ 1 \notin archived /\ 1 \notin back
             /\ ~madeArchived                  \* else its messages, and it, wait for the new session
             /\ restarts < MaxRestarts
             /\ phase' = "waiting" /\ heldMade' = TRUE /\ crashed' = TRUE    \* its stop follows the move: not yet
             /\ UNCHANGED <<fresh, busy, archived, passes, opened, early, back, heldIn, mails, movedFrom, begins,
                            restarts, merges>> /\ UNCHANGED newVars
             /\ UNCHANGED dropVars

\* The server stops and starts again mid-merge: taken up from the store, a running pass started again.
Restart == /\ phase \in {"waiting", "compacting"} /\ restarts < MaxRestarts
           /\ phase' = "waiting" /\ passes' = 0 /\ restarts' = restarts + 1
           \* a move a crash left half done is settled: the message is the new session's alone
           /\ heldIn' = IF crashed /\ Fault # "nodedupe" THEN heldIn \ {1} ELSE heldIn
           /\ movedFrom' = IF crashed THEN movedFrom \cup {1} ELSE movedFrom
           /\ crashed' = FALSE
           \* what it stopped and dropped is read back from the stop's records
           /\ kept' = IF Fault = "forget" THEN {} ELSE kept
           /\ UNCHANGED <<fresh, busy, archived, opened, early, begins, merges, back, heldMade, mails>> /\ UNCHANGED newVars
           /\ UNCHANGED <<stopped, told>>

\* Another merge, of the AI's sessions as they are then.
Again == /\ phase \in {"done", "failed"} /\ merges < MaxMerges /\ ~madeArchived
         /\ phase' = "none" /\ archived' = {} /\ busy' \in SUBSET Sources /\ fresh' \in BOOLEAN
         /\ passes' = 0 /\ opened' = FALSE /\ early' = FALSE /\ merges' = merges + 1
         /\ back' = {} /\ heldIn' = {} /\ heldMade' = FALSE /\ mails' = 0 /\ movedFrom' = {} /\ crashed' = FALSE
         /\ madeArchived' = FALSE /\ pending' = FALSE /\ cleared' = FALSE /\ passArchived' = FALSE
         /\ stopped' = {} /\ kept' = {} /\ told' = {}
         /\ UNCHANGED <<begins, restarts>>

Next == \/ crashed /\ Restart
        \/ ~crashed /\ (\/ Start \/ Tick \/ Hold \/ Opened \/ Fail \/ Restart \/ Again \/ MailHeld \/ CrashMove
                        \/ ArchiveNew \/ LoadNew \/ ClearMerge \/ ArchivePass
                        \/ \E s \in Sources : End(s) \/ Begin(s) \/ Gone(s) \/ LoadBack(s))

Spec == Init /\ [][Next]_vars

\* The server's pass runs while the merge waits (Hub::serveMerges on every pass of the server's loop).
FairSpec == Spec /\ WF_vars(Tick)

\* A merge whose archive of session 1 waits for its held messages while its work runs: the new session archived (so
\* they cannot move yet), the others archived. The code reaches it (merge_test hub_stops_a_source_whose_archive_waits:
\* a crash mid-move, the new session archived before the restarted pass, a new message held there); this model's
\* messages (one held in session 1 until it moves) do not, so the reversed witness WMergeHeldRun starts here.
HeldWaitInit == /\ fresh = FALSE /\ phase = "waiting" /\ busy = {1} /\ archived = Sources \ {1} /\ passes = 0
                /\ opened = FALSE /\ early = FALSE /\ back = {} /\ heldIn = {1} /\ heldMade = FALSE /\ mails = 1
                /\ movedFrom = {} /\ crashed = FALSE /\ madeArchived = TRUE /\ pending = FALSE /\ cleared = FALSE
                /\ passArchived = FALSE /\ stopped = {} /\ kept = {} /\ told = {} /\ begins = 0 /\ restarts = 0
                /\ merges = 1
HeldWaitSpec == HeldWaitInit /\ [][Next]_vars
HeldWaitFairSpec == HeldWaitSpec /\ WF_vars(Tick)

(* ---- the properties ---- *)

TypeOK == /\ fresh \in BOOLEAN /\ phase \in Phases /\ busy \subseteq Sources /\ archived \subseteq Sources
          /\ passes \in Nat /\ opened \in BOOLEAN /\ early \in BOOLEAN

\* No archived session's work runs on: it was stopped first (its turn, child agents and background work; Glenn,
\* 2026-12-09: "stop the sessions and anything they're running").
StoppedBeforeArchived == archived \cap busy = {}

\* Busy tabs never block /merge or /close all (Glenn, 2026-12-09: "you can' tjust wait"; 2026-12-10: "Make /close all
\* do the same thing as /close."): the server's pass (the command's first, and each after) leaves no session at work
\* in it, held messages or not (Johnny's review of #1293: only the archive waits for them, never the work); one still
\* at work after it is loaded back, out of the merge. An action property: between passes the person may start a turn
\* in a session a restart found open, and the next pass stops it.
BusyNeverWaited == [][(Start \/ Tick) => busy' \subseteq back']_vars

\* A merge or /close all never waits forever on its sessions' work: under the server's pass, Waiting ends, unless the
\* person keeps the new session archived (its opening, and the messages moving to it, wait for it to be loaded back).
WaitingEnds == phase = "waiting" ~> (phase # "waiting" \/ madeArchived)

\* The work of a session in a merge that waits is stopped under the server's pass, even while its archive waits for its
\* held messages (Johnny's review of #1293): a pass that left it running would change nothing, so this is liveness.
BusyStopped == \A s \in Sources :
                   (phase = "waiting" /\ s \in busy /\ s \notin back) ~> (s \notin busy \/ s \in back \/ phase # "waiting")

\* The one summary pass reads every session: it starts only once every one is archived, and they stay so when done.
CompactAfterAll == phase \in {"compacting", "done"} => archived \cup back = Sources

\* A session loaded back is never archived again by the merge, a restart included.
LoadedBackStays == back \cap archived = {}

\* Messages held for a session the merge archives move to the new session: never lost, never left in an archived one.
MailKept == /\ heldIn \cap archived = {}
            /\ (mails > 0 /\ heldIn = {}) => heldMade

\* A message is never held in a source and in the new session at once (a session it moved from holds none of what
\* moved), but in the moment a crash leaves, until the restart settles it: never given twice.
NoDoubleMail == ~crashed => heldIn \cap movedFrom = {}

\* ONE summary pass, never one per session (Glenn: "not n separate summaries, then merged"): at most one per server life.
OnePass == passes <= 1

\* /close all carries no summary: no pass, ever.
NoPassForCloseAll == (fresh /\ ~cleared) => passes = 0

\* The opening goes out exactly when a merge is done, and never for /close all.
OpenedOnlyDone == /\ opened => (phase = "done" /\ ~fresh)
                  /\ (phase = "done" /\ ~fresh /\ ~madeArchived) => opened

\* The new session never starts a turn before its opening.
NoTurnBeforeOpening == ~early

\* A failed merge gives every session back.
FailedRestored == phase = "failed" => archived = {}

\* The person archiving the summary pass's session brings no archived session back.
PassArchivedRevivesNothing == passArchived => (phase = "done" /\ archived \cup back = Sources)

\* A failed merge gives back exactly what it owes: it names every session whose work it stopped and queues again what
\* /merge's stop dropped from it, a restart between the stop and the failure included (the stop's record, in the stop's
\* own step; Johnny's review of #1293), and nothing /clear took (Johnny's review of #1302).
FailedGivesBack == phase = "failed" => told = stopped

Safety == TypeOK /\ StoppedBeforeArchived /\ CompactAfterAll /\ OnePass /\ NoPassForCloseAll /\ OpenedOnlyDone
          /\ NoTurnBeforeOpening /\ FailedRestored /\ LoadedBackStays /\ MailKept /\ NoDoubleMail
          /\ PassArchivedRevivesNothing /\ FailedGivesBack
=============================================================================
