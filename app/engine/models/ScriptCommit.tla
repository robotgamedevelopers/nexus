------------------------------ MODULE ScriptCommit ------------------------------
\* app/engine/script_commit.{h,cpp}: what one script call (a sprint tick above all) leaves behind, wherever it is cut.
\*
\* A call runs steps in order. A step finds its record unmarked, marks it, and owes one message for it: step "deal"
\* marks a card dealt and owes the seat its DEAL; step "done" marks a stream's done_emitted and owes the coordinator
\* STREAM DONE. A marked record is skipped by every later call, so a message lost after its mark is lost for good.
\*
\* The code stages marks and messages in the call, commits all of them in one store transaction when the script has
\* returned (messages as one outbox record), and sends from the outbox after it. A message carries an upstream id made
\* of its outbox record's key and its place, which the bus keeps with the message, so a second sending is not a second
\* message. Sent ones leave with the record, once all are sent; then the bus forgets the ids, which cannot come again.
\*
\* Fault = "none" is the code. Reversed witnesses:
\*   "dealdirect"   step "deal" commits on the spot and sends after it, inside the call, as the code did until this
\*                  model: a cut between the two loses the DEAL
\*   "donedirect"   the same for step "done": STREAM DONE is never sent
\*   "sendearly"    a step sends before the call has committed: a cut leaves a message for work that was not done
\*   "eraseearly"   the outbox record is erased before its messages are sent: a crash loses them
\*   "noid"         no upstream id: a crash between the sending and the erasing sends twice
\*   "forgetearly"  the bus forgets the ids while the outbox still holds their messages: the same, twice
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS MaxCuts, Fault

ASSUME Fault \in {"none", "dealdirect", "donedirect", "sendearly", "eraseearly", "noid", "forgetearly"}

Steps == <<"deal", "done">>
All == {"deal", "done"}

VARIABLES
    marked,     \* durable: the records whose step is done
    outbox,     \* durable: messages committed with their marks and not yet erased
    seen,       \* durable, the bus's: upstream ids taken
    sent,       \* how many messages of each step the bus holds
    pc,         \* the running call's next step; 0 when none runs
    staged,     \* the running call's marks, not durable
    owed,       \* a direct step's message still to send in this call ("" for none); only the two direct faults use it
    draining,   \* messages of the outbox taken up by this process, still to send
    cuts,       \* cuts and crashes so far (bound)
    gone,       \* the bus no longer knows the addressee: it refuses what is not sent yet
    refused     \* messages the bus refused for good, which are told (the audit log) and dropped

vars == <<marked, outbox, seen, sent, pc, staged, owed, draining, cuts, gone, refused>>

Init ==
    /\ marked = {}
    /\ outbox = {}
    /\ seen = {}
    /\ sent = [s \in All |-> 0]
    /\ pc = 0
    /\ staged = {}
    /\ owed = ""
    /\ draining = {}
    /\ cuts = 0
    /\ gone = FALSE
    /\ refused = {}

Direct(s) == (s = "deal" /\ Fault = "dealdirect") \/ (s = "done" /\ Fault = "donedirect")

\* A call starts once the outbox is empty: the calls before it are sent first.
Start ==
    /\ pc = 0
    /\ outbox = {}
    /\ draining = {}
    /\ pc' = 1
    /\ UNCHANGED <<marked, outbox, seen, sent, staged, owed, draining, cuts, gone, refused>>

Step ==
    /\ pc \in 1..Len(Steps)
    /\ owed = ""
    /\ LET s == Steps[pc] IN
       /\ pc' = pc + 1
       /\ IF s \in marked
          THEN UNCHANGED <<marked, staged, owed, sent>>
          ELSE /\ marked' = IF Direct(s) THEN marked \cup {s} ELSE marked
               /\ staged' = IF Direct(s) THEN staged ELSE staged \cup {s}
               /\ owed' = IF Direct(s) THEN s ELSE ""
               /\ sent' = IF Fault = "sendearly" THEN [sent EXCEPT ![s] = @ + 1] ELSE sent
    /\ UNCHANGED <<outbox, seen, draining, cuts, gone, refused>>

SendOwed ==
    /\ owed # ""
    /\ sent' = [sent EXCEPT ![owed] = @ + 1]
    /\ owed' = ""
    /\ UNCHANGED <<marked, outbox, seen, pc, staged, draining, cuts, gone, refused>>

\* The script returned: one transaction. Nothing staged, nothing written.
Commit ==
    /\ pc = Len(Steps) + 1
    /\ owed = ""
    /\ marked' = marked \cup staged
    /\ outbox' = IF Fault \in {"eraseearly", "sendearly"} THEN {} ELSE staged
    /\ draining' = IF Fault = "sendearly" THEN {} ELSE staged
    /\ staged' = {}
    /\ pc' = 0
    /\ UNCHANGED <<seen, sent, owed, cuts, gone, refused>>

\* The script is stopped (a deadline, an error) at any point: its call leaves nothing.
Cut ==
    /\ pc # 0
    /\ cuts < MaxCuts
    /\ cuts' = cuts + 1
    /\ pc' = 0
    /\ staged' = {}
    /\ owed' = ""
    /\ UNCHANGED <<marked, outbox, seen, sent, draining, gone, refused>>

Send(s) ==
    /\ pc = 0
    /\ s \in draining
    /\ draining' = draining \ {s}
    /\ IF s \in seen
       THEN UNCHANGED <<seen, sent, refused>>
       ELSE IF gone
       THEN /\ refused' = refused \cup {s}
            /\ UNCHANGED <<seen, sent>>
       ELSE /\ sent' = [sent EXCEPT ![s] = @ + 1]
            /\ seen' = IF Fault = "noid" THEN seen ELSE seen \cup {s}
            /\ UNCHANGED refused
    /\ UNCHANGED <<marked, outbox, pc, staged, owed, cuts, gone>>

Leave ==
    /\ ~gone
    /\ gone' = TRUE
    /\ UNCHANGED <<marked, outbox, seen, sent, pc, staged, owed, draining, cuts, refused>>

Erase ==
    /\ pc = 0
    /\ outbox # {}
    /\ draining = {}
    /\ outbox' = {}
    /\ UNCHANGED <<marked, seen, sent, pc, staged, owed, draining, cuts, gone, refused>>

Forget ==
    /\ pc = 0
    /\ seen # {}
    /\ outbox = {} \/ Fault = "forgetearly"
    /\ seen' = {}
    /\ UNCHANGED <<marked, outbox, sent, pc, staged, owed, draining, cuts, gone, refused>>

\* The process dies and starts again at any point: only the durable part is left, and the outbox is taken up again.
Crash ==
    /\ cuts < MaxCuts
    /\ cuts' = cuts + 1
    /\ pc' = 0
    /\ staged' = {}
    /\ owed' = ""
    /\ draining' = outbox
    /\ UNCHANGED <<marked, outbox, seen, sent, gone, refused>>

Next == Start \/ Step \/ SendOwed \/ Commit \/ Cut \/ Crash \/ Erase \/ Forget \/ Leave \/ \E s \in All : Send(s)

Spec == Init /\ [][Next]_vars
FairSpec == Spec /\ WF_vars(Start) /\ WF_vars(Step) /\ WF_vars(SendOwed) /\ WF_vars(Commit) /\ WF_vars(Erase)
                 /\ \A s \in All : WF_vars(Send(s))

TypeOK ==
    /\ marked \subseteq All /\ outbox \subseteq All /\ seen \subseteq All
    /\ staged \subseteq All /\ draining \subseteq All
    /\ sent \in [All -> 0..(MaxCuts + 2)]
    /\ pc \in 0..(Len(Steps) + 1)
    /\ owed \in All \cup {""}
    /\ cuts \in 0..MaxCuts
    /\ gone \in BOOLEAN
    /\ refused \subseteq All

\* A marked record's message is sent, still to come, or refused and told: never lost.
NothingLost == \A s \in marked : sent[s] > 0 \/ s \in outbox \/ s = owed \/ s \in refused
NothingTwice == \A s \in All : sent[s] <= 1
\* A message never speaks of work that is not committed.
OnlyAfterCommit == \A s \in All : (sent[s] > 0 \/ s \in refused) => s \in marked
\* A cut call leaves nothing: both steps are ready from the start, so the marks are none or all.
AllOrNothing == marked \in {{}, All}

\* When the cuts end, the end is that of a call never cut: every step marked, every message sent once (or refused, once
\* the addressee is gone), the outbox empty. A call that is cut every time makes no progress: that one tick stays
\* inside a script's limits is engine_script_commit_test's to show, at the size it names.
Settles == <>[](marked = All /\ outbox = {} /\ \A s \in All : sent[s] = 1 \/ (gone /\ s \in refused))
=============================================================================
