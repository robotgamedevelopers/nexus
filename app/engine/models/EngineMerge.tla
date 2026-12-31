------------------------- MODULE EngineMerge -------------------------
(* /merge and /close all's durable record (app/engine/merge_close_all.cpp,
   app/engine/merge_record.h): every session of one AI is stopped first
   and archived at once, never waited on; one session is left. A merge is
   kept in the store from before anything is archived until it is done; a
   restart resumes what is still open (adopting an orphan pass or starting
   the pass again) or fails what never got that far, and a failure loads
   every archived source back and queues what its stops dropped again,
   exactly once. The summary pass runs once per server life, and no turn
   opens in the merged session before its opening goes out.

   What a crash does to the store itself is the store's own model; here
   every record write is durable once taken, and a restart keeps the
   record, the sessions, and their queues. What is checked here is the
   record's state machine over restarts: sources stopped once, dropped
   prompts requeued exactly once (the ghost `owed` takes down what each
   stop dropped, which no restart changes, so giving back twice or giving
   back nothing both fail), no session both live and archived, the record
   written before the first archive, and one pass per server life.

   Fault selects a broken variant for the reversed witnesses:
     "nostop"  a busy source is archived without being stopped first
     "wait"    the pass starts while a busy source is still open
     "forget"  a restart loses what the record's stops dropped.
   The failure's already-there guard (no double give-back across a crash between the requeue and the
   marked record) covers a window this model abstracts atomically; the desktop test's double restart
   checks exactly-once instead, and NoDoubleQueue holds the accounting here. *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS MaxId, MaxHeld, MaxCrashes, Fault

VARIABLES
    phase,    \* none, merging, summarizing, done, failed: the record's phase
    open,     \* the live sessions
    arch,     \* the archived sessions
    src,      \* the merge's sources
    new,      \* the merged session; 0 for none
    pass,     \* the summary pass's session; 0 for none
    turn,     \* the sessions with a turn open
    stopped,  \* the sessions a stop ended, history: never leaves
    dropped,  \* what each source's stop dropped, as the record keeps it
    owed,     \* ghost: what each source's stop dropped, taken down at the merge; no restart changes it
    gave,     \* ghost: what the failure put back, latched at the failure; the give-back, once
    kept,     \* ghost: the live queue the failure left alone, latched at the failure
    after,    \* ghost: prompts typed after the failure; what the queue holds past the give-back
    queued,   \* what each session's queue holds
    held,     \* the person's prompts waiting for the opening
    opened,   \* the merged session's opening went out
    answered, \* the pass answered with a summary
    back,     \* sources the person loaded back mid-pass: named, not summarized
    fresh,    \* ghost: the merged sessions made
    lives,    \* ghost: the server's lives; a restart starts another
    passruns, \* ghost: summary passes started
    crashes   \* ghost: how often the server went

vars == <<phase, open, arch, src, new, pass, turn, stopped, dropped, owed, gave, kept, after, queued,
          held, opened, answered, back, fresh, lives, passruns, crashes>>

Ids == 1..MaxId
NoId == 0
Zero == [i \in Ids |-> 0]
AtMostOne(f) == \A i \in Ids : f[i] <= 1

Init ==
    /\ phase = "none" /\ open = {1} /\ arch = {} /\ src = {} /\ new = NoId /\ pass = NoId
    /\ turn = {} /\ stopped = {} /\ dropped = Zero /\ owed = Zero /\ gave = Zero /\ kept = Zero /\ after = Zero /\ queued = Zero
    /\ held = 0 /\ opened = FALSE /\ answered = FALSE /\ back = {}
    /\ fresh = {} /\ lives = 1 /\ passruns = 0 /\ crashes = 0

\* The person's prompt opens the session's turn when nothing of theirs is
\* running, or queues behind what waits; a prompt typed to the merged
\* session while the pass runs waits for the opening instead.
\* One prompt waiting per session at most (dropped and owed are taken down 0/1): more would ride the same
\* record steps, and the give-back counts stay exact.
\* No prompt is typed in the merge's own tick: the merge runs start to finish before the next prompt is
\* dispatched, so the record's snapshot stands as taken. (Prompts typed before it are in the snapshot.)
Type(i) ==
    /\ i \in open /\ Cardinality(open) < MaxId /\ queued[i] = 0
    /\ phase # "merging"
    /\ (IF phase = "summarizing" /\ i = new THEN held < MaxHeld ELSE TRUE)
    /\ CASE phase = "summarizing" /\ i = new -> /\ held' = held + 1
                                                   /\ UNCHANGED <<queued, gave, kept, after, turn>>
             [] i \in turn -> /\ queued' = [queued EXCEPT ![i] = @ + 1]
                                /\ (IF phase = "failed" THEN after' = [after EXCEPT ![i] = @ + 1]
                                    ELSE UNCHANGED after)
                                /\ UNCHANGED <<held, gave, kept, turn>>
             [] OTHER -> /\ turn' = turn \cup {i}
                          /\ UNCHANGED <<queued, after, held, gave, kept>>
    /\ UNCHANGED <<phase, open, arch, src, new, pass, stopped, dropped, owed, opened, answered, back,
                   fresh, lives, passruns, crashes>>

TypeHeld(i) ==
    /\ i \in open /\ phase = "summarizing" /\ i = new /\ held < MaxHeld
    /\ held' = held + 1
    /\ UNCHANGED <<phase, open, arch, src, new, pass, turn, stopped, dropped, owed, queued, opened, answered, back, gave, kept, after,
                   fresh, lives, passruns, crashes>>

\* The pass takes no prompt.
PassPrompt == UNCHANGED vars

\* /merge: every open session is taken in, and what each one's queue holds is written down first.
\* Every source is taken as mid-turn: the merge must stop busy sessions first, and a merge of idle
\* sessions is the special case where there is nothing to stop.
Merge ==
    /\ phase = "none"
    /\ phase' = "merging" /\ src' = open /\ dropped' = queued /\ owed' = queued
    /\ turn' = turn \cup open
    /\ gave' = Zero /\ kept' = Zero /\ after' = Zero
    /\ UNCHANGED <<open, arch, new, pass, stopped, queued, held, opened, answered, back,
                   fresh, lives, passruns, crashes>>

\* The merged session opens, named for the merge.
MkNew ==
    /\ phase = "merging" /\ new = NoId
    /\ \E id \in Ids \ (open \cup arch) : new' = id /\ open' = open \cup {id} /\ fresh' = fresh \cup {id}
    /\ UNCHANGED <<phase, arch, src, pass, turn, stopped, dropped, owed, queued, held, opened, answered, back, gave, kept, after,
                   lives, passruns, crashes>>

\* A source is stopped first, then archived at once: its turn ends at the harness, and the stop drops the
\* queue (the record already wrote down what it holds); a prompt typed after the snapshot never comes back.
\* Without the stop ("nostop"), the archived session's turn runs on.
StopArchive(i) ==
    /\ phase = "merging" /\ i \in src /\ i \in open /\ i \notin stopped
    /\ IF Fault = "nostop" THEN UNCHANGED <<stopped, turn>>
       ELSE /\ stopped' = stopped \cup {i} /\ turn' = turn \ {i}
    /\ open' = open \ {i} /\ arch' = arch \cup {i} /\ queued' = [queued EXCEPT ![i] = 0]
    /\ UNCHANGED <<phase, src, new, pass, dropped, owed, held, opened, answered, back, gave, kept, after,
                   fresh, lives, passruns, crashes>>

\* The summary pass starts once every source is archived: one pass, on the AI's own sessions.
PassStart ==
    /\ phase = "merging" /\ new # NoId /\ pass = NoId /\ passruns < lives + 1
    /\ (IF Fault = "wait" THEN TRUE ELSE src \subseteq arch)
    /\ \E id \in Ids \ (open \cup arch) : pass' = id /\ open' = open \cup {id} /\ turn' = turn \cup {id}
    /\ phase' = "summarizing" /\ answered' = FALSE /\ passruns' = passruns + 1
    /\ UNCHANGED <<arch, src, new, stopped, dropped, owed, queued, held, opened, back, gave, kept, after, fresh, lives, crashes>>

\* The pass answers with a summary: its turn ends.
Answer ==
    /\ phase = "summarizing" /\ pass \in open /\ pass \in turn
    /\ turn' = turn \ {pass} /\ answered' = TRUE
    /\ UNCHANGED <<phase, open, arch, src, new, pass, stopped, dropped, owed, queued, held, opened, back, gave, kept, after,
                   fresh, lives, passruns, crashes>>

\* The summary opens the merged session: the pass is archived, the opening goes out, and what waited for it
\* goes after it, in order. Sessions loaded back meanwhile are named, not summarized.
Complete ==
    /\ phase = "summarizing" /\ answered
    /\ open' = (open \ {pass}) \cup {new} /\ arch' = arch \cup {pass} /\ turn' = (turn \ {pass}) \cup {new}
    /\ opened' = TRUE /\ queued' = [queued EXCEPT ![new] = @ + held] /\ held' = 0
    /\ phase' = "done"
    /\ UNCHANGED <<src, new, pass, stopped, dropped, owed, back, gave, kept, after, answered, fresh, lives, passruns, crashes>>

\* The pass's session was closed before it answered, or /clear ended it: no summary, nothing comes back.
FreshEnd ==
    /\ phase = "summarizing"
    /\ open' = open \ {pass} /\ arch' = arch \cup {pass} /\ turn' = turn \ {pass}
    /\ phase' = "done"
    /\ UNCHANGED <<src, new, pass, stopped, dropped, owed, queued, held, opened, answered, back, gave, kept, after,
                   fresh, lives, passruns, crashes>>

\* The merge fails: every archived source comes back, and what its stop dropped is queued again, exactly once.
\* The pass's own session ends with the merge: stopped first, then archived, like any source.
Fail ==
    /\ phase \in {"merging", "summarizing"}
    /\ LET restored == src \cap arch
           opened1 == open \cup restored
           archived1 == arch \ src
       IN /\ open' = (IF pass \in opened1 THEN opened1 \ {pass} ELSE opened1)
          /\ arch' = (IF pass \in opened1 THEN archived1 \cup {pass} ELSE archived1)
          /\ turn' = (IF pass \in opened1 THEN turn \ {pass} ELSE turn)
          /\ queued' = [i \in Ids |-> IF i \in restored THEN dropped[i] ELSE queued[i]]
          /\ gave' = [i \in Ids |-> IF i \in restored THEN dropped[i] ELSE gave[i]]
          /\ kept' = [i \in Ids |-> IF i \in restored THEN 0 ELSE queued[i]]
    /\ phase' = "failed"
    /\ UNCHANGED <<src, new, pass, stopped, dropped, owed, held, opened, answered, back, after,
                   fresh, lives, passruns, crashes>>

\* The person loads a source back mid-pass: it stays open, out of the merge, named in the opening.
LoadBack(i) ==
    /\ phase \in {"merging", "summarizing"} /\ i \in src /\ i \in arch
    /\ arch' = arch \ {i} /\ open' = open \cup {i} /\ back' = back \cup {i}
    /\ UNCHANGED <<phase, src, new, pass, turn, stopped, dropped, owed, queued, held, opened, answered, gave, kept, after,
                   fresh, lives, passruns, crashes>>

\* The person archives the merged session mid-pass: the merge fails instead of waiting for a load-back.
\* The failure's own give-back, with the merged session staying archived:Fail's open and archived sets both
\* keep the sources, and lose the merged session.
LoseNew ==
    /\ phase = "summarizing" /\ new \in open
    /\ LET restored == src \cap arch
           opened1 == (open \cup restored) \ {new}
           archived1 == (arch \cup {new}) \ src
       IN /\ open' = (IF pass \in opened1 THEN opened1 \ {pass} ELSE opened1)
          /\ arch' = (IF pass \in opened1 THEN archived1 \cup {pass} ELSE archived1)
          /\ turn' = (IF pass \in opened1 THEN turn \ {pass} ELSE turn)
          /\ queued' = [i \in Ids |-> IF i \in restored THEN dropped[i] ELSE queued[i]]
          /\ gave' = [i \in Ids |-> IF i \in restored THEN dropped[i] ELSE gave[i]]
          /\ kept' = [i \in Ids |-> IF i \in restored THEN 0 ELSE queued[i]]
    /\ phase' = "failed"
    /\ UNCHANGED <<src, new, pass, stopped, dropped, owed, held, opened, answered, back, after,
                   fresh, lives, passruns, crashes>>

\* /clear in the merged session ends the merge with no summary.
Clear ==
    /\ phase = "summarizing" /\ FreshEnd

\* The server goes and comes back: the record, the sessions and their queues are durable, so nothing about
\* them changes; only a "forget" fault loses what the stops dropped. A new life may resume the pass.
Restart ==
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1 /\ lives' = lives + 1
    /\ (IF Fault = "forget" THEN dropped' = Zero ELSE UNCHANGED dropped)
    /\ UNCHANGED <<phase, open, arch, src, new, pass, turn, stopped, owed, queued, held, opened, answered, back, gave, kept, after,
                   fresh, passruns>>

\* A restart with everything archived resumes the pass instead of failing.
Resume ==
    /\ phase = "merging" /\ new # NoId /\ src \subseteq arch /\ pass = NoId
    /\ \E id \in Ids \ (open \cup arch) : pass' = id /\ open' = open \cup {id} /\ turn' = turn \cup {id}
    /\ phase' = "summarizing" /\ passruns' = passruns + 1
    /\ UNCHANGED <<arch, src, new, stopped, dropped, owed, queued, held, opened, answered, back, gave, kept, after, fresh, lives, crashes>>

Next ==
    \/ \E i \in Ids : Type(i) \/ TypeHeld(i) \/ StopArchive(i) \/ LoadBack(i)
    \/ PassPrompt \/ Merge \/ MkNew \/ PassStart \/ Answer \/ Complete \/ FreshEnd
    \/ Fail \/ LoseNew \/ Clear \/ Restart \/ Resume

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in {"none", "merging", "summarizing", "done", "failed"}
    /\ open \subseteq Ids /\ arch \subseteq Ids /\ open \cap arch = {}
    /\ src \subseteq Ids /\ new \in Ids \cup {NoId} /\ pass \in Ids \cup {NoId} /\ turn \subseteq open
    /\ stopped \subseteq Ids /\ back \subseteq src
    /\ AtMostOne(dropped) /\ AtMostOne(owed) /\ AtMostOne(gave) /\ AtMostOne(kept) /\ AtMostOne(after) /\ \A i \in Ids : queued[i] <= 2
    /\ held <= MaxHeld /\ opened \in BOOLEAN /\ answered \in BOOLEAN
    /\ lives >= 1 /\ passruns <= lives + 1 /\ crashes <= MaxCrashes

\* A merge stops a busy session before it archives it: no archived session's turn runs on.
TurnStopped == arch \cap turn = {}

\* The pass starts only once every source is archived.
SourcesArchived == phase = "summarizing" => src \subseteq (arch \cup back)

\* A failure loads every archived source back, and queues what its stop dropped again, exactly once. gave
\* latches what the failure put back and kept what it left alone: together they are what the merge owed.
\* A session the person loaded back meanwhile is out of the merge: it keeps its live queue, and neither ghost
\* counts it. (forget loses the record's copy, so the failure puts back nothing.)
FailedGivesBack == phase = "failed" => (src \ back) \subseteq open /\ \A i \in src \ back : gave[i] + kept[i] = owed[i]

\* What a session's queue holds never outruns what its stop dropped: given back once, never twice. Only
\* sessions still in the merge are held to it: one loaded back keeps its live queue, out of the merge.
NoDoubleQueue == phase = "failed" => \A i \in src \ back : queued[i] = gave[i] + kept[i] + after[i]

\* While the merge runs, no turn opens in the merged session before its opening goes out, and what waited
\* for it goes after it. Once the merge failed or ended with no summary, the left session is an ordinary one:
\* the person typing there opens a turn like anywhere else.
NoTurnBeforeOpening == phase \in {"merging", "summarizing"} => (new \in turn => opened)
HeldDelivered == opened => held = 0

\* One summary pass per server life.
OnePass == passruns <= lives
=============================================================================
