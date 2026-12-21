---------------------------- MODULE AppMerge ----------------------------
\* /merge and /close all in nexus v2 (app/merge/merge.h Run, app/merge/coordinator.cpp; docs/merge.md).
\* One merge of one AI's Sources into a new session, a server that may crash and start again (MaxCrashes), the AI
\* beginning work in any source not yet archived at any time, and the person's /clear.
\*
\* What it holds (each with a reversed witness under witnesses/, by Fault):
\*   StoppedBeforeArchived  no archived source is at work: a busy one is stopped before its archive ("nostop")
\*   NeverWaits             the step that archives never skips a busy source to wait for it ("waitbusy")
\*   ArchivedStaysArchived  no outcome (failure, /clear, restart) un-archives a source: v2's one-way archive,
\*                          AppBus ArchivedStaysArchived, roadmap v2-merge-keeps-archived ("unarchive")
\*   OnePassPerLife         at most one summary pass per server life ("twopass")
\*   NoPassForCloseAll      /close all never runs a pass
\*   OpeningOnce            the opening is given at most once, crashes included: the host gives each key once
\*                          ("twice": a host that gives again)
\*   OpenedOnlyDone         the opening goes only once the merge is done with a summary
EXTENDS Naturals, FiniteSets

CONSTANTS Sources, MaxCrashes, Fault

Faults == {"none", "nostop", "waitbusy", "unarchive", "twopass", "twice"}

VARIABLES
    phase,          \* "idle", "archiving", "compacting", "done", "failed"
    closeAll,       \* typed as /close all
    fresh,          \* no pass: /close all, or /clear meanwhile
    busy,           \* [Sources -> BOOLEAN]: the AI at work in it
    archived,       \* [Sources -> BOOLEAN]
    everArchived,   \* history: archived once
    waited,         \* history: a step left a busy source open to wait for it
    passLife,       \* passes started in this server life
    passTotal,      \* passes started, all lives
    passRunning,
    owed,           \* the record says the opening is owed (written before the give)
    givenKey,       \* the host gave the opening's key
    opened,         \* times the AI was given the opening
    summarized,     \* the pass answered with text
    crashes

vars == <<phase, closeAll, fresh, busy, archived, everArchived, waited, passLife, passTotal, passRunning, owed,
          givenKey, opened, summarized, crashes>>

Init ==
    /\ phase = "idle"
    /\ closeAll \in BOOLEAN
    /\ fresh = FALSE
    /\ busy \in [Sources -> BOOLEAN]
    /\ archived = [s \in Sources |-> FALSE]
    /\ everArchived = [s \in Sources |-> FALSE]
    /\ waited = FALSE
    /\ passLife = 0 /\ passTotal = 0 /\ passRunning = FALSE
    /\ owed = FALSE /\ givenKey = FALSE /\ opened = 0 /\ summarized = FALSE
    /\ crashes = 0

\* The AI begins work in a source still open (a turn, a wake, child agents).
Work(s) ==
    /\ ~archived[s] /\ ~busy[s]
    /\ busy' = [busy EXCEPT ![s] = TRUE]
    /\ UNCHANGED <<phase, closeAll, fresh, archived, everArchived, waited, passLife, passTotal, passRunning, owed,
                   givenKey, opened, summarized, crashes>>

Start ==
    /\ phase = "idle"
    /\ phase' = "archiving"
    /\ fresh' = closeAll
    /\ UNCHANGED <<closeAll, busy, archived, everArchived, waited, passLife, passTotal, passRunning, owed, givenKey,
                   opened, summarized, crashes>>

\* The coordinator's archive step (Run::tick then each source stopped, then archived, in one call): every source still
\* open, busy or not. `done` is the subset reached before a crash cut the call short (all of them when none did).
ArchiveStep(done) ==
    LET open == {s \in Sources : ~archived[s]}
        skip == IF Fault = "waitbusy" THEN {s \in open : busy[s]} ELSE {}
        take == (done \cap open) \ skip
    IN
    /\ phase = "archiving"
    /\ open # {}
    /\ busy' = [s \in Sources |-> IF s \in take /\ Fault # "nostop" THEN FALSE ELSE busy[s]]
    /\ archived' = [s \in Sources |-> archived[s] \/ s \in take]
    /\ everArchived' = [s \in Sources |-> everArchived[s] \/ s \in take]
    /\ waited' = (waited \/ skip # {})
    /\ UNCHANGED <<phase, closeAll, fresh, passTotal, owed, givenKey, opened, summarized>>

Archive == ArchiveStep(Sources) /\ UNCHANGED <<passLife, passRunning, crashes>>
\* A crash cuts the step short: the part done stays in the store; the server starts again.
ArchiveCut ==
    \E done \in SUBSET Sources :
        /\ done # Sources /\ crashes < MaxCrashes
        /\ ArchiveStep(done)
        /\ crashes' = crashes + 1 /\ passLife' = 0 /\ passRunning' = FALSE

Settle ==
    /\ phase = "archiving"
    /\ \A s \in Sources : archived[s]
    /\ phase' = IF fresh THEN "done" ELSE "compacting"
    /\ UNCHANGED <<closeAll, fresh, busy, archived, everArchived, waited, passLife, passTotal, passRunning, owed,
                   givenKey, opened, summarized, crashes>>

PassStart ==
    /\ phase = "compacting"
    \* serve() on every pass: Run::tick starts a pass only with none in this life ("twopass": on every tick).
    /\ ((~passRunning /\ passLife = 0) \/ Fault = "twopass")
    /\ passTotal < 3
    /\ passLife' = passLife + 1 /\ passTotal' = passTotal + 1 /\ passRunning' = TRUE
    /\ UNCHANGED <<phase, closeAll, fresh, busy, archived, everArchived, waited, owed, givenKey, opened, summarized,
                   crashes>>

\* The pass answers with text: the record says done, opening owed (open_with keeps it before the give).
PassOk ==
    /\ phase = "compacting" /\ passRunning
    /\ phase' = "done" /\ owed' = TRUE /\ summarized' = TRUE /\ passRunning' = FALSE
    /\ UNCHANGED <<closeAll, fresh, busy, archived, everArchived, waited, passLife, passTotal, givenKey, opened,
                   crashes>>

\* A real error: the merge fails. Archived stays archived ("unarchive" gives them back, as v1 did).
Fail ==
    /\ phase \in {"archiving", "compacting"}
    /\ phase' = "failed" /\ passRunning' = FALSE
    /\ archived' = IF Fault = "unarchive" THEN [s \in Sources |-> FALSE] ELSE archived
    /\ UNCHANGED <<closeAll, fresh, busy, everArchived, waited, passLife, passTotal, owed, givenKey, opened, summarized,
                   crashes>>

\* /clear in the new session (or the person closing the pass's session): ends as /close all.
Clear ==
    /\ phase \in {"archiving", "compacting"}
    /\ fresh' = TRUE /\ passRunning' = FALSE
    /\ phase' = IF phase = "compacting" THEN "done" ELSE phase
    /\ UNCHANGED <<closeAll, busy, archived, everArchived, waited, passLife, passTotal, owed, givenKey, opened,
                   summarized, crashes>>

\* give_owed: the host gives the opening under its key, once ("twice": a host that gives a key again).
Give ==
    /\ owed
    /\ opened' = IF givenKey /\ Fault # "twice" THEN opened ELSE opened + 1
    /\ givenKey' = TRUE
    /\ owed' = FALSE
    /\ UNCHANGED <<phase, closeAll, fresh, busy, archived, everArchived, waited, passLife, passTotal, passRunning,
                   summarized, crashes>>

\* A crash between the give and the record's "owed 0": the record still says owed; the host's key says given.
GiveCut ==
    /\ owed /\ ~givenKey /\ crashes < MaxCrashes
    /\ opened' = opened + 1 /\ givenKey' = TRUE
    /\ crashes' = crashes + 1 /\ passLife' = 0 /\ passRunning' = FALSE
    /\ UNCHANGED <<phase, closeAll, fresh, busy, archived, everArchived, waited, passTotal, owed, summarized>>

\* The server stops and starts again: what is in the store (phase, archived, owed) stays; the pass in memory is gone.
Crash ==
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1 /\ passLife' = 0 /\ passRunning' = FALSE
    /\ UNCHANGED <<phase, closeAll, fresh, busy, archived, everArchived, waited, passTotal, owed, givenKey, opened,
                   summarized>>

Next ==
    \/ \E s \in Sources : Work(s)
    \/ Start \/ Archive \/ ArchiveCut \/ Settle \/ PassStart \/ PassOk \/ Fail \/ Clear \/ Give \/ GiveCut
    \/ Crash

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in {"idle", "archiving", "compacting", "done", "failed"}
    /\ closeAll \in BOOLEAN /\ fresh \in BOOLEAN
    /\ busy \in [Sources -> BOOLEAN] /\ archived \in [Sources -> BOOLEAN] /\ everArchived \in [Sources -> BOOLEAN]
    /\ passLife \in 0..3 /\ passTotal \in 0..3 /\ opened \in 0..3 /\ crashes \in 0..MaxCrashes
    /\ Fault \in Faults

StoppedBeforeArchived == \A s \in Sources : archived[s] => ~busy[s]
NeverWaits == ~waited
ArchivedStaysArchived == \A s \in Sources : everArchived[s] => archived[s]
OnePassPerLife == passLife <= 1
NoPassForCloseAll == closeAll => passTotal = 0
OpeningOnce == opened <= 1
OpenedOnlyDone == opened > 0 => (phase = "done" /\ summarized /\ ~closeAll)
=============================================================================
