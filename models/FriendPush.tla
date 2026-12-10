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
(* child agents (the pips the window draws), the kinds it turned off,     *)
(* the changes held for it with the time the oldest came (0 when none),  *)
(* the new AIs                                                            *)
(* waiting to be told it, and the clock in ticks (a tick is half the       *)
(* coalescing window in the code: Window is 2). The other kinds (model,    *)
(* account, credits, goal and the rest) are held and given as working and  *)
(* stopped are; the walk drives them as such, and they add only state.     *)
(*                                                                         *)
(* The actions: a turn opens (Open) or ends (Close); a child agent comes   *)
(* or goes (Kids); a new AI is added (AddAI); an AI turns kinds off or on  *)
(* (Mask); time passes (Tick); and an                                      *)
(* AI that is not working is given what waits for it (Give: at the start  *)
(* of its next turn, or woken for a new AI).                               *)
(*                                                                         *)
(* The rules kept: a change never goes to the AI it is about             *)
(* (NeverToSelf); a kind an AI turned off is never held for it (Filtered);*)
(* an AI going between working and idle is held once per recipient, its   *)
(* latest change (OnePerFriend);                                          *)
(* and, as action properties, nothing is given inside a running turn      *)
(* (NoMidTurn); held changes are given only once the oldest is a window   *)
(* old, a new AI at once (Coalesced); and a pip coming or going holds      *)
(* nothing (PipsQuiet). Liveness: a new AI's note reaches every AI it waits*)
(* for (JoinedGiven).                                                      *)
(*                                                                         *)
(* The reversed witnesses (models/witnesses/WFriendPush*.cfg), each a bug  *)
(* the design rules out: a note given mid-turn, a pip told while the turn  *)
(* runs, a change told to its own AI, a note given before the window, a    *)
(* change told to its own AI, a note given before the window, a kind held *)
(* though turned off, flips held one by one. Bound to the code by FriendPushTrace.tla, whose      *)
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

\* The kinds this model tells: a turn starting and ending, a new AI.
Told == {"working", "stopped"}
Kinds == Told \cup {"ai-added"}
Event == [k : Told, a : AIs]

ASSUME MaskKinds \subseteq Kinds

VARIABLES present, st, kids, off, held, first, joined, clock

vars == <<present, st, kids, off, held, first, joined, clock>>

\* The faults, for the reversed witnesses: each drops one rule of the design.
\*   "mid"   a note given though the AI's turn runs
\*   "pips"  a child agent coming or going told as the AI starting or stopping work
\*   "self"  a change held for the AI it is about too
\*   "early" held changes given before the oldest is a window old
\*   "unfiltered" a change held whatever kinds the recipient turned off
\*   "piled" each turn starting or ending held as its own change, never one per AI

TypeOK ==
    /\ present \subseteq AIs
    /\ st \in [AIs -> {"idle", "working"}]
    /\ kids \in [AIs -> 0..1]
    /\ off \in [AIs -> SUBSET MaskKinds]
    /\ \A r \in AIs : held[r] \in Seq(Event) /\ Len(held[r]) <= MaxHeld
    /\ first \in [AIs -> 0..MaxClock]
    /\ \A r \in AIs : joined[r] \in Seq(AIs)
    /\ clock \in 0..MaxClock

Init ==
    /\ present = Starting
    /\ st = [r \in AIs |-> "idle"]
    /\ kids = [r \in AIs |-> 0]
    /\ off = [r \in AIs |-> {}]
    /\ held = [r \in AIs |-> <<>>]
    /\ first = [r \in AIs |-> 0]
    /\ joined = [r \in AIs |-> <<>>]
    /\ clock = 0

\* Who is told a change of kind k about AI a: every configured AI but a that has not turned k off (filtered before it
\* is held, FriendNotes::observe).
To(F, a, k) == {r \in present : ("self" \in F \/ r /= a) /\ ("unfiltered" \in F \/ k \notin off[r])}

\* An AI going between working and idle is one change held per recipient, its latest (FriendNotes::observe; the note
\* says since when and how often): an earlier one about the same AI goes, so flips never pile up past real news (the
\* cold reader's audit, 2026-12-05: ~50 alternating lines). With "piled", each is held as it comes. Then the newest
\* MaxHeld changes are kept; an older one is let go.
Hold(F, h, e) ==
    LET c == IF "piled" \in F THEN h ELSE SelectSeq(h, LAMBDA x : x.a /= e.a)
    IN IF Len(c) >= MaxHeld THEN Append(Tail(c), e) ELSE Append(c, e)

Emit(F, a, k) ==
    /\ held' = [r \in AIs |-> IF r \in To(F, a, k) THEN Hold(F, held[r], [k |-> k, a |-> a]) ELSE held[r]]
    /\ first' = [r \in AIs |-> IF r \in To(F, a, k) /\ held[r] = <<>> THEN clock ELSE first[r]]

\* What friends see of an AI: working while its turn runs or a child of it works (the strip's Busy is working too).
Shown(a) == st[a] = "working" \/ kids[a] > 0

\* A turn opening or ending is told only where it changes what friends see: with a child at work it was working already.
Open(F, a) ==
    /\ a \in present /\ st[a] = "idle"
    /\ st' = [st EXCEPT ![a] = "working"]
    /\ IF kids[a] = 0 THEN Emit(F, a, "working") ELSE UNCHANGED <<held, first>>
    /\ UNCHANGED <<present, kids, off, joined, clock>>

Close(F, a) ==
    /\ a \in present /\ st[a] = "working"
    /\ st' = [st EXCEPT ![a] = "idle"]
    /\ IF kids[a] = 0 THEN Emit(F, a, "stopped") ELSE UNCHANGED <<held, first>>
    /\ UNCHANGED <<present, kids, off, joined, clock>>

\* A child agent comes or goes: the window's pips change, and nothing is told (Glenn: never push on pips), unless it
\* changes what friends see: a background child starting with no turn running (idle to Busy) is starting work, and
\* the last one ending (Busy to idle) is stopping it. With "pips", every child that comes is told, its turn running or
\* not.
Kids(F, a, n) ==
    /\ a \in present /\ n /= kids[a]
    /\ kids' = [kids EXCEPT ![a] = n]
    /\ IF "pips" \in F /\ n > kids[a] THEN Emit(F, a, "working")
       ELSE IF st[a] = "idle" /\ kids[a] = 0 THEN Emit(F, a, "working")
       ELSE IF st[a] = "idle" /\ n = 0 THEN Emit(F, a, "stopped")
       ELSE UNCHANGED <<held, first>>
    /\ UNCHANGED <<present, st, off, joined, clock>>

\* A new AI: its own note, never coalesced, for every AI that has ai-added on.
AddAI(F, n) ==
    /\ n \in AIs \ present
    /\ present' = present \cup {n}
    /\ joined' = [r \in AIs |->
                    IF r \in present /\ ("unfiltered" \in F \/ "ai-added" \notin off[r])
                    THEN Append(joined[r], n) ELSE joined[r]]
    /\ UNCHANGED <<st, kids, off, held, first, clock>>

\* An AI sets the kinds it has off (nexus_bus_status notify); what it holds of a kind turned off goes.
Mask(a, K) ==
    /\ a \in present /\ K \subseteq MaskKinds /\ K /= off[a]
    /\ off' = [off EXCEPT ![a] = K]
    /\ held' = [held EXCEPT ![a] = SelectSeq(held[a], LAMBDA e : e.k \notin K)]
    /\ first' = IF held'[a] = <<>> THEN [first EXCEPT ![a] = 0] ELSE first
    /\ joined' = [joined EXCEPT ![a] = IF "ai-added" \in K THEN <<>> ELSE joined[a]]
    /\ UNCHANGED <<present, st, kids, clock>>

Tick ==
    /\ clock < MaxClock
    /\ clock' = clock + 1
    /\ UNCHANGED <<present, st, kids, off, held, first, joined>>

\* What waits for r is given it, when its turn is about to open or it is woken for a new AI: the new AIs, each its own
\* note, and the held changes once the oldest is a window old (FriendNotes::ready, given). Never while its turn runs
\* (Hub::notesGivable); background children between turns do not block delivery.
Aged(F, r) == held[r] /= <<>> /\ ("early" \in F \/ clock >= first[r] + Window)
Give(F, r) ==
    /\ r \in present
    /\ "mid" \in F \/ st[r] = "idle"
    /\ joined[r] /= <<>> \/ Aged(F, r)
    /\ joined' = [joined EXCEPT ![r] = <<>>]
    /\ held' = IF Aged(F, r) THEN [held EXCEPT ![r] = <<>>] ELSE held
    /\ first' = IF Aged(F, r) THEN [first EXCEPT ![r] = 0] ELSE first
    /\ UNCHANGED <<present, st, kids, off, clock>>

NextWith(F) ==
    \/ \E a \in AIs : Open(F, a) \/ Close(F, a) \/ AddAI(F, a) \/ Give(F, a)
    \/ \E a \in AIs, n \in 0..1 : Kids(F, a, n)
    \/ \E a \in AIs, K \in SUBSET MaskKinds : Mask(a, K)
    \/ Tick

Next == NextWith({})

Fairness == \A a \in AIs : SF_vars(Give({}, a))

Spec == Init /\ [][Next]_vars /\ Fairness

MidTurnSpec == Init /\ [][NextWith({"mid"})]_vars
PipsSpec == Init /\ [][NextWith({"pips"})]_vars
SelfSpec == Init /\ [][NextWith({"self"})]_vars
EarlySpec == Init /\ [][NextWith({"early"})]_vars
UnfilteredSpec == Init /\ [][NextWith({"unfiltered"})]_vars
PiledSpec == Init /\ [][NextWith({"piled"})]_vars

NeverToSelf ==
    \A r \in AIs : /\ \A i \in 1..Len(held[r]) : held[r][i].a /= r
                   /\ \A i \in 1..Len(joined[r]) : joined[r][i] /= r

Filtered ==
    \A r \in AIs : /\ \A i \in 1..Len(held[r]) : held[r][i].k \notin off[r]
                   /\ joined[r] /= <<>> => "ai-added" \notin off[r]

\* r given a note: a new AI's note or its held changes leave it, by no change of the kinds it has off.
Given(r) == off'[r] = off[r] /\ ((joined[r] /= <<>> /\ joined'[r] = <<>>) \/ (held[r] /= <<>> /\ held'[r] = <<>>))

NoMidTurn == [][\A r \in AIs : Given(r) => st[r] = "idle"]_vars

Coalesced == [][\A r \in AIs : (off'[r] = off[r] /\ held[r] /= <<>> /\ held'[r] = <<>>) => clock >= first[r] + Window]_vars

HeldBounded == \A r \in AIs : Len(held[r]) <= MaxHeld

\* At most one change about each AI's work held for a recipient: its latest state (every kind this model tells is one).
OnePerFriend == \A r \in AIs : \A i, j \in 1..Len(held[r]) : i /= j => held[r][i].a /= held[r][j].a

\* A child coming or going that leaves what friends see as it was holds nothing.
PipsQuiet == [][\A a \in AIs : (kids'[a] /= kids[a] /\ st[a] = "working") => (held' = held /\ joined' = joined)]_vars

\* A new AI's note reaches every AI it waits for (given, or the AI turned ai-added off), once its turns return to
\* idle (background children between turns do not starve delivery).
JoinedGiven == \A r \in AIs : ([]<>(st[r] = "idle")) => (joined[r] /= <<>> ~> joined[r] = <<>>)
=============================================================================
