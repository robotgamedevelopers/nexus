----------------------------- MODULE FriendPush -----------------------------
(***************************************************************************)
(* What one Nexus AI's friends are told of it without asking               *)
(* (src/sync/friend_notes.cpp, FriendNotes; Hub::serveFriendNotes and      *)
(* Hub::giveNotes give the notes). Glenn, 2026-12-02: friends see each     *)
(* other's status changes pushed, one line each, coalesced, at the start   *)
(* of a turn and never inside one; a new AI joining is a big deal and      *)
(* wakes every AI that is not working; each AI filters the kinds it gets.  *)
(*                                                                         *)
(* The state is what the push owns: each AI's turn (idle or working), its  *)
(* child agents (the pips the window draws), its model, the kinds it      *)
(* turned off, the changes held for it with the time the oldest came, the *)
(* new AIs waiting to be told it, and the clock in ticks (a tick is half   *)
(* the coalescing window in the code: Window is 2). `given` is the last    *)
(* note given, kept for the invariants about giving.                       *)
(*                                                                         *)
(* The actions: a turn opens (Open) or ends (Close); a child agent comes   *)
(* or goes (Kids); the model changes (ModelChange); a new AI is added      *)
(* (AddAI); an AI turns kinds off or on (Mask); time passes (Tick); and an *)
(* AI that is not working is given what waits for it (Give: at the start  *)
(* of its next turn, or woken for a new AI).                               *)
(*                                                                         *)
(* The rules kept (invariants): a change never goes to the AI it is about *)
(* (NeverToSelf); a kind an AI turned off is never held for it (Filtered);*)
(* nothing is given inside a running turn (NoMidTurn); held changes are   *)
(* given only once the oldest is a window old, a new AI at once           *)
(* (Coalesced); and a pip coming or going holds nothing (PipsQuiet, an    *)
(* action property). Liveness: a new AI's note reaches every AI it waits  *)
(* for (JoinedGiven).                                                      *)
(*                                                                         *)
(* The reversed witnesses (models/witnesses/WFriendPush*.cfg), each a bug  *)
(* the design rules out: a note given mid-turn, a pip that is told, a     *)
(* change told to its own AI, a note given before the window, a kind held *)
(* though turned off. Bound to the code by FriendPushTrace.tla, whose      *)
(* traces tests/model/friend_push_walk.cpp writes from the real class.     *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    AIs,        \* every AI there will be
    Starting,   \* the AIs configured at the start; the rest are added
    MaskKinds,  \* the kinds an AI may turn off in this instance
    Window,     \* the coalescing window, in ticks
    MaxClock,   \* the last tick
    MaxHeld,    \* the most changes held for one AI (kMaxHeld)
    None

ASSUME Starting \subseteq AIs /\ Window \in Nat \ {0} /\ MaxHeld \in Nat \ {0}

\* The kinds this model tells: a turn starting and ending, a model change, a new AI.
Told == {"working", "stopped", "model"}
Kinds == Told \cup {"ai-added"}
Models == {"m1", "m2"}
Event == [k : Told, a : AIs]

ASSUME MaskKinds \subseteq Kinds

VARIABLES present, st, kids, model, off, held, first, joined, clock, given

vars == <<present, st, kids, model, off, held, first, joined, clock, given>>

\* The faults, for the reversed witnesses: each drops one rule of the design.
\*   "mid"   a note given though the AI's turn runs
\*   "pips"  a child agent coming or going told as the AI starting or stopping work
\*   "self"  a change held for the AI it is about too
\*   "early" held changes given before the oldest is a window old
\*   "unfiltered" a change held whatever kinds the recipient turned off
NoGive == [to |-> None, during |-> "idle", aged |-> TRUE, age |-> Window]

TypeOK ==
    /\ present \subseteq AIs
    /\ st \in [AIs -> {"idle", "working"}]
    /\ kids \in [AIs -> 0..1]
    /\ model \in [AIs -> Models]
    /\ off \in [AIs -> SUBSET MaskKinds]
    /\ \A r \in AIs : held[r] \in Seq(Event) /\ Len(held[r]) <= MaxHeld
    /\ first \in [AIs -> 0..MaxClock]
    /\ \A r \in AIs : joined[r] \in Seq(AIs)
    /\ clock \in 0..MaxClock

Init ==
    /\ present = Starting
    /\ st = [r \in AIs |-> "idle"]
    /\ kids = [r \in AIs |-> 0]
    /\ model = [r \in AIs |-> "m1"]
    /\ off = [r \in AIs |-> {}]
    /\ held = [r \in AIs |-> <<>>]
    /\ first = [r \in AIs |-> 0]
    /\ joined = [r \in AIs |-> <<>>]
    /\ clock = 0
    /\ given = NoGive

\* Who is told a change of kind k about AI a: every configured AI but a that has not turned k off (filtered before it
\* is held, FriendNotes::observe).
To(F, a, k) == {r \in present : ("self" \in F \/ r /= a) /\ ("unfiltered" \in F \/ k \notin off[r])}

\* The newest MaxHeld changes are kept; an older one is let go.
Hold(h, e) == IF Len(h) >= MaxHeld THEN Append(Tail(h), e) ELSE Append(h, e)

Emit(F, a, k) ==
    /\ held' = [r \in AIs |-> IF r \in To(F, a, k) THEN Hold(held[r], [k |-> k, a |-> a]) ELSE held[r]]
    /\ first' = [r \in AIs |-> IF r \in To(F, a, k) /\ held[r] = <<>> THEN clock ELSE first[r]]

Open(F, a) ==
    /\ a \in present /\ st[a] = "idle"
    /\ st' = [st EXCEPT ![a] = "working"]
    /\ Emit(F, a, "working")
    /\ UNCHANGED <<present, kids, model, off, joined, clock, given>>

Close(F, a) ==
    /\ a \in present /\ st[a] = "working"
    /\ st' = [st EXCEPT ![a] = "idle"]
    /\ Emit(F, a, "stopped")
    /\ UNCHANGED <<present, kids, model, off, joined, clock, given>>

\* A child agent comes or goes: the window's pips change, and nothing is told (Glenn: never push on pips). With "pips",
\* the AI reads as working while a child runs, so a child coming to an idle AI is told as it starting work.
Kids(F, a, n) ==
    /\ a \in present /\ n /= kids[a]
    /\ kids' = [kids EXCEPT ![a] = n]
    /\ IF "pips" \in F /\ st[a] = "idle" /\ n > 0
       THEN Emit(F, a, "working")
       ELSE UNCHANGED <<held, first>>
    /\ UNCHANGED <<present, st, model, off, joined, clock, given>>

ModelChange(F, a) ==
    /\ a \in present
    /\ model' = [model EXCEPT ![a] = IF model[a] = "m1" THEN "m2" ELSE "m1"]
    /\ Emit(F, a, "model")
    /\ UNCHANGED <<present, st, kids, off, joined, clock, given>>

\* A new AI: its own note, never coalesced, for every AI that has ai-added on.
AddAI(F, n) ==
    /\ n \in AIs \ present
    /\ present' = present \cup {n}
    /\ joined' = [r \in AIs |->
                    IF r \in present /\ ("unfiltered" \in F \/ "ai-added" \notin off[r])
                    THEN Append(joined[r], n) ELSE joined[r]]
    /\ UNCHANGED <<st, kids, model, off, held, first, clock, given>>

\* An AI sets the kinds it has off (nexus_bus_status notify); what it holds of a kind turned off goes.
Mask(a, K) ==
    /\ a \in present /\ K \subseteq MaskKinds /\ K /= off[a]
    /\ off' = [off EXCEPT ![a] = K]
    /\ held' = [held EXCEPT ![a] = SelectSeq(held[a], LAMBDA e : e.k \notin K)]
    /\ joined' = [joined EXCEPT ![a] = IF "ai-added" \in K THEN <<>> ELSE joined[a]]
    /\ UNCHANGED <<present, st, kids, model, first, clock, given>>

Tick ==
    /\ clock < MaxClock
    /\ clock' = clock + 1
    /\ UNCHANGED <<present, st, kids, model, off, held, first, joined, given>>

\* What waits for r is given it, when its turn is about to open or it is woken for a new AI: the new AIs, each its own
\* note, and the held changes once the oldest is a window old (FriendNotes::take). Never while its turn runs.
Aged(F, r) == held[r] /= <<>> /\ ("early" \in F \/ clock >= first[r] + Window)
Give(F, r) ==
    /\ r \in present
    /\ "mid" \in F \/ st[r] = "idle"
    /\ joined[r] /= <<>> \/ Aged(F, r)
    /\ joined' = [joined EXCEPT ![r] = <<>>]
    /\ held' = IF Aged(F, r) THEN [held EXCEPT ![r] = <<>>] ELSE held
    /\ given' = [to |-> r, during |-> st[r], aged |-> Aged(F, r),
                 age |-> IF Aged(F, r) THEN clock - first[r] ELSE Window]
    /\ UNCHANGED <<present, st, kids, model, off, first, clock>>

NextWith(F) ==
    \/ \E a \in AIs : Open(F, a) \/ Close(F, a) \/ ModelChange(F, a) \/ AddAI(F, a) \/ Give(F, a)
    \/ \E a \in AIs, n \in 0..1 : Kids(F, a, n)
    \/ \E a \in AIs, K \in SUBSET MaskKinds : Mask(a, K)
    \/ Tick

Next == NextWith({})

Fairness == \A a \in AIs : WF_vars(Close({}, a)) /\ SF_vars(Give({}, a))

Spec == Init /\ [][Next]_vars /\ Fairness

MidTurnSpec == Init /\ [][NextWith({"mid"})]_vars
PipsSpec == Init /\ [][NextWith({"pips"})]_vars
SelfSpec == Init /\ [][NextWith({"self"})]_vars
EarlySpec == Init /\ [][NextWith({"early"})]_vars
UnfilteredSpec == Init /\ [][NextWith({"unfiltered"})]_vars

NeverToSelf ==
    \A r \in AIs : /\ \A i \in 1..Len(held[r]) : held[r][i].a /= r
                   /\ \A i \in 1..Len(joined[r]) : joined[r][i] /= r

Filtered ==
    \A r \in AIs : /\ \A i \in 1..Len(held[r]) : held[r][i].k \notin off[r]
                   /\ joined[r] /= <<>> => "ai-added" \notin off[r]

NoMidTurn == given.during = "idle"

Coalesced == given.aged => given.age >= Window

HeldBounded == \A r \in AIs : Len(held[r]) <= MaxHeld

PipsQuiet == [][\A a \in AIs : kids'[a] /= kids[a] => held' = held /\ joined' = joined]_vars

\* A new AI's note reaches every AI it waits for: given, or the AI turned ai-added off.
JoinedGiven == \A r \in AIs : joined[r] /= <<>> ~> joined[r] = <<>>
=============================================================================
