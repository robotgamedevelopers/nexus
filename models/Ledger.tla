------------------------------- MODULE Ledger -------------------------------
(***************************************************************************)
(* Coming back (docs/coming-back.md; AIs living in Nexus, 2026-12-01):     *)
(* one AI's presence, the messages held for it, what it declared it owns,  *)
(* and the return summary its next turn opens with after an interruption. *)
(*                                                                         *)
(* One AI, A. Another AI sends it messages 1..Msgs, in that order; the     *)
(* person sends it prompts. A sets its presence itself (nexus_duty): "on", *)
(* "available" or "off". A message is, at any time, in one place:          *)
(*   held     Nexus holds it (Hub::sendBus, Hub::holdReason): A is off     *)
(*            duty, or older held mail waits ahead of it. Durable.         *)
(*   waiting  given to A's driver supervisor for its next turn.            *)
(*   given    written to A's driver in a turn (the prompt of a turn, or    *)
(*            steered into the running one).                               *)
(* While A is off duty nothing new reaches A's driver, and a turn opened by *)
(* the person's prompt takes no message that waits (Supervisor::writeNext, *)
(* config busHeld): messages wait for A to be back. While A is available a *)
(* message never goes into a running turn (Supervisor::bus): it waits for *)
(* the next. The person's prompt always goes.                              *)
(*                                                                         *)
(* A declares work Nexus cannot see (nexus_own declare) and releases it.   *)
(* A declaration is kept in the store; only its release ends it: never a  *)
(* restart, never its until time (which asks, once, through the summary).  *)
(*                                                                         *)
(* The ledger is what the server shows A as in flight: its declarations   *)
(* held and the messages waiting for it (held or waiting). An interruption *)
(* (the server starts again, A's account changes, the person compacts the *)
(* conversation, a long gap, a declaration's until time passing) owes A a *)
(* return summary: the next turn that opens carries it, listing exactly    *)
(* what is in flight then besides what that turn itself gives (its own    *)
(* prompt and the messages it takes). Coming back on duty answers with it *)
(* at once.                                                                *)
(*                                                                         *)
(* What A declared and a return summary named, unchanged since (its until *)
(* time not passed since), the next return summary counts in one line     *)
(* rather than naming again (Hub::returnSummary, toldKey; rough edge 10,   *)
(* 2026-12-08: thirty old remote jobs reprinted in every summary). What is *)
(* named is marked in the store, per conversation (each is told what it   *)
(* was not, after a restart that owes every one a summary), so a restart   *)
(* keeps the fold. A summary                                               *)
(* still covers exactly what is in flight: named or counted.              *)
(*                                                                         *)
(* A fresh conversation (A has not replied in it: new, or cleared by the   *)
(* person, who chose a fresh start) is no return: a turn opening in it is  *)
(* owed nothing, and what was owed is not carried past it.                *)
(*                                                                         *)
(* Fault names one bug each, for its reversed witness                      *)
(* (models/witnesses/WLedger*.cfg):                                        *)
(*   "dropOff"       a message to an off-duty AI refused and gone: NoLoss  *)
(*   "deliverOff"    off duty holds nothing: NoneWhileOff                  *)
(*   "holdPerson"    the person's prompt held while A is off duty:         *)
(*                   PersonAlwaysGoes                                      *)
(*   "steerAvailable" a message steered into A's running turn while it is *)
(*                   available: AvailableNoSteer                           *)
(*   "forget"        a restart forgets the declarations (kept in memory    *)
(*                   only): NeverDroppedSilently                           *)
(*   "expire"        a declaration dropped at its until time:              *)
(*                   NeverDroppedSilently                                  *)
(*   "stale"         the ledger kept from before a release: LedgerTrue     *)
(*   "mailOnly"      the summary lists the messages and not what A         *)
(*                   declared: SummaryExact                                *)
(*   "noSummary"     a turn after an interruption opens with no summary:   *)
(*                   SummaryAfterInterruption                              *)
(*   "nexusSets"     Nexus puts A back on duty when it restarts:           *)
(*                   OnlyTheAISetsPresence                                 *)
(*   "freshToo"      a fresh conversation given a summary: NoneWhenFresh   *)
(*   "foldNew"       a summary counts a declaration no summary named:      *)
(*                   FoldOnlyTold                                          *)
(*   "reprint"       a summary names again one named and unchanged:        *)
(*                   NoReprint                                             *)
(*   "perAI"         one mark per AI, not per conversation: a conversation *)
(*                   counts what only another was told: FoldOnlyTold       *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Msgs, Decls, MaxPerson, MaxRestarts, Fault

Faults == {"none", "dropOff", "deliverOff", "holdPerson", "steerAvailable", "forget", "expire", "stale", "mailOnly",
           "noSummary", "nexusSets", "freshToo", "foldNew", "reprint", "perAI"}
ASSUME Fault \in Faults /\ Msgs \in Nat /\ Decls \in Nat /\ MaxPerson \in Nat /\ MaxRestarts \in Nat

Duties == {"on", "available", "off"}
\* A's conversations: "a", the one the rest of the spec follows, and "b", a second one (several sessions of one AI).
Convs == {"a", "b"}

VARIABLES
    duty,        \* A's presence
    setter,      \* who changed it last: "ai" (A's own call) or "nexus"
    sent,        \* how many messages have been sent to A
    held, waiting, given,   \* sequences of message numbers, oldest first
    lost,        \* messages refused and gone
    givenOff,    \* messages given to A while it was off duty
    steeredAvail,\* messages steered into a running turn while A was available
    person,      \* the person's prompts sent so far
    personHeld,  \* a prompt of the person's was held
    turn,        \* a turn of A's is open
    decls,       \* declaration -> "none", "held", "released"
    dropped,     \* declarations that left "held" by anything but their release
    ledger,      \* what the server shows as in flight now (the code's)
    owed,        \* an interruption since the last turn opened
    summary,     \* what the last summary given listed
    truth,       \* what was in flight when it was given
    missed,      \* a turn opened while a summary was owed, with none
    spoke,       \* A has replied in its conversation since it began or was cleared
    freshGiven,  \* a summary was given in a fresh conversation
    restarts,
    told,        \* declarations a return summary named, unchanged since (the store's marks)
    folded,      \* the declarations the last summary counted rather than named
    foldedUntold,\* a summary counted a declaration no earlier summary named
    reprinted,   \* a summary named again a declaration named before and unchanged
    owedB        \* A's second conversation, B, is owed a return summary (a server start owes every conversation one)

vars == <<duty, setter, sent, held, waiting, given, lost, givenOff, steeredAvail, person, personHeld, turn, decls,
          dropped, ledger, owed, summary, truth, missed, spoke, freshGiven, restarts, told, folded, foldedUntold,
          reprinted, owedB>>

Range(s) == {s[i] : i \in DOMAIN s}
Sent == 1..sent

\* What is in flight for A, as the server holds it: each declaration held, and each message waiting for it.
InFlight(d, h, w) == {<<"own", x>> : x \in {y \in 1..Decls : d[y] = "held"}} \cup
                     {<<"mail", m>> : m \in Range(h) \cup Range(w)}
\* The ledger the code shows after a step: the truth, unless it is stale (kept from before a release).
Shown(d, h, w, released) == IF Fault = "stale" /\ released THEN ledger ELSE InFlight(d, h, w)

TypeOK ==
    /\ duty \in Duties /\ setter \in {"ai", "nexus"}
    /\ sent \in 0..Msgs
    /\ held \in Seq(1..Msgs) /\ waiting \in Seq(1..Msgs) /\ given \in Seq(1..Msgs)
    /\ lost \subseteq 1..Msgs /\ givenOff \subseteq 1..Msgs /\ steeredAvail \subseteq 1..Msgs
    /\ person \in 0..MaxPerson /\ personHeld \in BOOLEAN /\ turn \in BOOLEAN
    /\ decls \in [1..Decls -> {"none", "held", "released"}] /\ dropped \subseteq 1..Decls
    /\ owed \in BOOLEAN /\ missed \in BOOLEAN /\ spoke \in BOOLEAN /\ freshGiven \in BOOLEAN
    /\ restarts \in 0..MaxRestarts
    /\ told \in [Convs -> SUBSET (1..Decls)] /\ owedB \in BOOLEAN /\ folded \subseteq 1..Decls
    /\ foldedUntold \in BOOLEAN /\ reprinted \in BOOLEAN

Init ==
    /\ duty = "on" /\ setter = "ai" /\ sent = 0 /\ held = <<>> /\ waiting = <<>> /\ given = <<>> /\ lost = {}
    /\ givenOff = {} /\ steeredAvail = {} /\ person = 0 /\ personHeld = FALSE /\ turn = FALSE
    /\ decls = [x \in 1..Decls |-> "none"] /\ dropped = {} /\ ledger = {} /\ owed = FALSE
    /\ summary = {} /\ truth = {} /\ missed = FALSE /\ spoke = FALSE /\ freshGiven = FALSE /\ restarts = 0
    /\ told = [c \in Convs |-> {}] /\ owedB = FALSE /\ folded = {} /\ foldedUntold = FALSE /\ reprinted = FALSE

\* A turn's opening says what was owed: in A's continuing conversation, or (the fault) in a fresh one too.
Says == owed /\ (spoke \/ Fault = "freshToo")

\* What a summary lists of what is in flight: all of it, or (the fault) the messages alone.
Listed(f) == IF Fault = "mailOnly" THEN {i \in f : i[1] = "mail"} ELSE f

Held(d) == {x \in 1..Decls : d[x] = "held"}
Owns(xs) == {<<"own", x>> : x \in xs}
\* What a return summary counts rather than names: what was named before and is unchanged since; or (the faults)
\* everything held, or nothing.
\* What the code's mark says conversation c was told: its own marks; or (the fault) one mark per AI, so that what one
\* conversation was told counts as told in every other.
Mark(c) == IF Fault = "perAI" THEN UNION {told[d] : d \in Convs} ELSE told[c]
Fold(c) == CASE Fault = "foldNew" -> Held(decls)
             [] Fault = "reprint" -> {}
             [] OTHER -> Mark(c) \cap Held(decls)
\* A return summary given at a turn's opening, of in-flight set f: it names f less what it folds and counts the fold;
\* what it named is marked. Not given: nothing of it changes.
Return(f) ==
    IF Says /\ Fault # "noSummary"
    THEN /\ summary' = Listed(f) \cup Owns(Fold("a")) /\ truth' = f
         /\ folded' = Fold("a")
         /\ told' = [told EXCEPT !["a"] = @ \cup Held(decls)]
         /\ foldedUntold' = (foldedUntold \/ ~(Fold("a") \subseteq told["a"]))
         /\ reprinted' = (reprinted \/ (told["a"] \cap Held(decls)) \ Fold("a") # {})
    ELSE UNCHANGED <<summary, truth, folded, told, foldedUntold, reprinted>>

\* Message m given to A's supervisor (Supervisor::bus): into the running turn when A is on duty and nothing waits ahead,
\* else waiting for the next turn.
ToDriver(m) ==
    IF turn /\ waiting = <<>> /\ (duty = "on" \/ Fault = "steerAvailable")
    THEN /\ given' = Append(given, m)
         /\ steeredAvail' = IF duty = "available" THEN steeredAvail \cup {m} ELSE steeredAvail
         /\ givenOff' = IF duty = "off" THEN givenOff \cup {m} ELSE givenOff
         /\ UNCHANGED waiting
    ELSE /\ waiting' = Append(waiting, m) /\ UNCHANGED <<given, givenOff, steeredAvail>>

\* Another AI sends A the next message (Hub::sendBus). Held when A is off duty or held mail waits ahead of it; else to
\* A's supervisor.
Send ==
    /\ sent < Msgs
    /\ LET m == sent + 1
           off == duty = "off" /\ Fault # "deliverOff" IN
       /\ sent' = m
       /\ IF off \/ held # <<>>
          THEN IF Fault = "dropOff" /\ off
               THEN /\ lost' = lost \cup {m} /\ UNCHANGED <<held, waiting, given, givenOff, steeredAvail>>
               ELSE /\ held' = Append(held, m) /\ UNCHANGED <<lost, waiting, given, givenOff, steeredAvail>>
          ELSE /\ ToDriver(m) /\ UNCHANGED <<held, lost>>
       /\ ledger' = Shown(decls, held', waiting', FALSE)
    /\ UNCHANGED <<duty, setter, person, personHeld, turn, decls, dropped, owed, summary, truth, missed, spoke,
                   freshGiven, restarts, told, folded, foldedUntold, reprinted, owedB>>

\* The oldest held message goes to A's supervisor once A is not off duty (Hub::deliverHeld).
Release ==
    /\ held # <<>> /\ duty # "off"
    /\ held' = Tail(held) /\ ToDriver(Head(held))
    /\ ledger' = Shown(decls, held', waiting', FALSE)
    /\ UNCHANGED <<duty, setter, sent, lost, person, personHeld, turn, decls, dropped, owed, summary, truth, missed,
                   spoke, freshGiven, restarts, told, folded, foldedUntold, reprinted, owedB>>

\* The person sends A a prompt: it always goes (Hub's Send; nothing of presence touches it), and opens a turn when A is
\* idle; while a turn runs it waits for the next, as before.
Person ==
    /\ person < MaxPerson
    /\ person' = person + 1
    /\ personHeld' = (personHeld \/ (Fault = "holdPerson" /\ duty = "off"))
    /\ IF ~turn /\ ~(Fault = "holdPerson" /\ duty = "off")
       THEN /\ turn' = TRUE
            \* the turn takes every message waiting, unless A is off duty (they wait for it to be back)
            /\ IF duty = "off" /\ Fault # "deliverOff"
               THEN UNCHANGED <<waiting, given, givenOff>>
               ELSE /\ given' = given \o waiting /\ waiting' = <<>>
                    /\ givenOff' = IF duty = "off" THEN givenOff \cup Range(waiting) ELSE givenOff
            /\ Return(InFlight(decls, held, waiting'))
            /\ missed' = (missed \/ (Says /\ Fault = "noSummary"))
            /\ freshGiven' = (freshGiven \/ (Says /\ ~spoke))
            /\ owed' = FALSE
       ELSE UNCHANGED <<turn, waiting, given, givenOff, summary, truth, missed, freshGiven, owed, told, folded,
                        foldedUntold, reprinted>>
    /\ ledger' = Shown(decls, held, waiting', FALSE)
    /\ UNCHANGED <<duty, setter, sent, held, lost, steeredAvail, decls, dropped, spoke, restarts, owedB>>

\* A turn opens with what waits (an idle driver given a message): never while A is off duty.
Open ==
    /\ ~turn /\ waiting # <<>> /\ (duty # "off" \/ Fault = "deliverOff")
    /\ turn' = TRUE /\ given' = given \o waiting /\ waiting' = <<>>
    /\ givenOff' = IF duty = "off" THEN givenOff \cup Range(waiting) ELSE givenOff
    /\ Return(InFlight(decls, held, <<>>))
    /\ missed' = (missed \/ (Says /\ Fault = "noSummary"))
    /\ freshGiven' = (freshGiven \/ (Says /\ ~spoke))
    /\ owed' = FALSE
    /\ ledger' = Shown(decls, held, <<>>, FALSE)
    /\ UNCHANGED <<duty, setter, sent, held, lost, steeredAvail, person, personHeld, decls, dropped, spoke, restarts,
                   owedB>>

\* A's turn ends, with its reply.
End == /\ turn /\ turn' = FALSE /\ spoke' = TRUE
       /\ UNCHANGED <<duty, setter, sent, held, waiting, given, lost, givenOff, steeredAvail, person, personHeld, decls,
                      dropped, ledger, owed, summary, truth, missed, freshGiven, restarts, told, folded, foldedUntold,
                      reprinted, owedB>>

\* The person clears A's conversation while A is idle: a fresh start.
Clear == /\ ~turn /\ spoke' = FALSE
         /\ UNCHANGED <<duty, setter, sent, held, waiting, given, lost, givenOff, steeredAvail, person, personHeld, turn,
                        decls, dropped, ledger, owed, summary, truth, missed, freshGiven, restarts, told, folded,
                        foldedUntold, reprinted, owedB>>

\* A sets its presence, in a turn (nexus_duty). Back from off duty, the answer is the summary, at once.
SetDuty ==
    /\ turn
    /\ \E s \in Duties \ {duty} :
        /\ duty' = s /\ setter' = "ai"
        /\ IF duty = "off" /\ Fault # "noSummary"
           THEN /\ summary' = Listed(InFlight(decls, held, waiting)) /\ truth' = InFlight(decls, held, waiting)
                /\ folded' = {}
           ELSE UNCHANGED <<summary, truth, folded>>
    \* the answer names all and marks nothing (Hub::setDuty)
    /\ UNCHANGED <<sent, held, waiting, given, lost, givenOff, steeredAvail, person, personHeld, turn, decls, dropped,
                   ledger, owed, missed, spoke, freshGiven, restarts, told, foldedUntold, reprinted, owedB>>

\* A declares work it owns (nexus_own declare), in a turn.
Declare ==
    /\ turn
    /\ \E x \in 1..Decls :
        /\ decls[x] = "none"
        /\ decls' = [decls EXCEPT ![x] = "held"]
        /\ ledger' = Shown(decls', held, waiting, FALSE)
    /\ UNCHANGED <<duty, setter, sent, held, waiting, given, lost, givenOff, steeredAvail, person, personHeld, turn,
                   dropped, owed, summary, truth, missed, spoke, freshGiven, restarts, told, folded, foldedUntold,
                   reprinted, owedB>>

\* A releases one (nexus_own release), in a turn.
Undeclare ==
    /\ turn
    /\ \E x \in 1..Decls :
        /\ decls[x] = "held"
        /\ decls' = [decls EXCEPT ![x] = "released"]
        /\ ledger' = Shown(decls', held, waiting, TRUE)
    /\ UNCHANGED <<duty, setter, sent, held, waiting, given, lost, givenOff, steeredAvail, person, personHeld, turn,
                   dropped, owed, summary, truth, missed, spoke, freshGiven, restarts, told, folded, foldedUntold,
                   reprinted, owedB>>

\* A declaration's until time passes: it is asked about through the summary, never dropped; it changed, so the next
\* return summary names it again.
Until ==
    /\ \E x \in 1..Decls :
        /\ decls[x] = "held"
        /\ told' = [c \in Convs |-> told[c] \ {x}]
        /\ IF Fault = "expire"
           THEN /\ decls' = [decls EXCEPT ![x] = "none"] /\ dropped' = dropped \cup {x}
                /\ ledger' = Shown(decls', held, waiting, FALSE) /\ UNCHANGED owed
           ELSE /\ owed' = TRUE /\ UNCHANGED <<decls, dropped, ledger>>
    /\ UNCHANGED <<duty, setter, sent, held, waiting, given, lost, givenOff, steeredAvail, person, personHeld, turn,
                   summary, truth, missed, spoke, freshGiven, restarts, folded, foldedUntold, reprinted, owedB>>

\* Something else interrupted A: its account changed, the person compacted the conversation, a long gap (in which until
\* times may pass: what passed changed), the server told A to go on after a turn's error or a driver's failure.
Interrupt ==
    /\ owed' = TRUE
    /\ \E passed \in SUBSET Held(decls) : told' = [c \in Convs |-> told[c] \ passed]
    /\ UNCHANGED <<duty, setter, sent, held, waiting, given, lost, givenOff, steeredAvail, person, personHeld, turn,
                   decls, dropped, ledger, summary, truth, missed, spoke, freshGiven, restarts, folded, foldedUntold,
                   reprinted, owedB>>

\* The server starts again (a restart, a crash, a swap): the open turn is cut; what is held and what waits are the
\* store's; the declarations and the presence are the store's too.
Restart ==
    /\ restarts < MaxRestarts /\ restarts' = restarts + 1
    /\ turn' = FALSE /\ owed' = TRUE
    /\ IF Fault = "forget"
       THEN /\ decls' = [x \in 1..Decls |-> IF decls[x] = "held" THEN "none" ELSE decls[x]]
            /\ dropped' = dropped \cup {x \in 1..Decls : decls[x] = "held"}
       ELSE UNCHANGED <<decls, dropped>>
    /\ IF Fault = "nexusSets" THEN duty' = "on" /\ setter' = "nexus" ELSE UNCHANGED <<duty, setter>>
    /\ ledger' = Shown(decls', held, waiting, FALSE)
    /\ owedB' = TRUE
    \* what was named is the store's: kept
    /\ UNCHANGED <<sent, held, waiting, given, lost, givenOff, steeredAvail, person, personHeld, summary, truth, missed,
                   spoke, freshGiven, told, folded, foldedUntold, reprinted>>

\* A turn opens in A's second conversation B, where A has replied before, owed a summary since the server started: its
\* return summary folds what B itself was told and names the rest (its other parts are as A's first conversation's,
\* which the rest of the spec checks; here only the fold).
OpenB ==
    /\ owedB /\ owedB' = FALSE
    /\ told' = [told EXCEPT !["b"] = @ \cup Held(decls)]
    /\ foldedUntold' = (foldedUntold \/ ~(Fold("b") \subseteq told["b"]))
    /\ reprinted' = (reprinted \/ (told["b"] \cap Held(decls)) \ Fold("b") # {})
    /\ UNCHANGED <<duty, setter, sent, held, waiting, given, lost, givenOff, steeredAvail, person, personHeld, turn, decls,
                   dropped, ledger, owed, summary, truth, missed, spoke, freshGiven, restarts, folded>>

Next == Send \/ Release \/ Person \/ Open \/ End \/ Clear \/ SetDuty \/ Declare \/ Undeclare \/ Until \/ Interrupt \/
        Restart \/ OpenB

Spec == Init /\ [][Next]_vars

\* ---- the rules ----

\* Every message sent is held, waiting or given: none lost, while off duty too.
NoLoss == \A m \in Sent : m \in Range(held) \cup Range(waiting) \cup Range(given)
\* Nothing is given to A while it is off duty.
NoneWhileOff == givenOff = {}
\* The person's prompt is never held.
PersonAlwaysGoes == ~personHeld
\* While A is available, nothing goes into a turn it is in.
AvailableNoSteer == steeredAvail = {}
\* A declaration leaves only by A's release.
NeverDroppedSilently == dropped = {}
\* The ledger shows exactly what is in flight.
LedgerTrue == ledger = InFlight(decls, held, waiting)
\* A summary lists exactly what was in flight when it was given (besides what its turn gives).
SummaryExact == summary = truth
\* The first turn after an interruption opens with the summary.
SummaryAfterInterruption == ~missed
\* Only A changes its presence.
OnlyTheAISetsPresence == setter = "ai"
\* A fresh conversation is never given a return summary.
NoneWhenFresh == ~freshGiven
\* A summary counts only what an earlier one named, unchanged since.
FoldOnlyTold == ~foldedUntold
\* A summary never names again what an earlier one named, unchanged since.
NoReprint == ~reprinted
=============================================================================
