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
(* child agents (the pips the window draws), whether the person stopped it *)
(* (stopped: Hub::stopped) and whether its session is broken (down), the   *)
(* kinds it turned off,                                                    *)
(* the changes held for it with the time the oldest came (0 when none),  *)
(* the new AIs                                                            *)
(* waiting to be told it, and the clock in ticks (a tick is half the       *)
(* coalescing window in the code: Window is 2). The other kinds (model,    *)
(* account, credits, goal and the rest) are held and given as working and  *)
(* turn-ended are; the walk drives them as such, and they add only state.  *)
(*                                                                         *)
(* The stopped state (Glenn, 2026-12-10: "All friends are stopped except   *)
(* you. You should be able to see this?" / "Nobody else but me can stop an *)
(* AI so the name seems somewhat redundant." / "it seems that a turn       *)
(* ended, and a session broke are different states."): the person's stop  *)
(* is told as stopped and its end at the person's prompt as stopped too;   *)
(* a turn ending is turn-ended, a session breaking session-broke. While an *)
(* AI is stopped nothing about it is told as a turn ending: not the turn   *)
(* the stop cuts, nor its last child ending (StopNotTurnEnded), and a      *)
(* session breaking is never told as a turn ending (BrokeNotTurnEnded).    *)
(*                                                                         *)
(* The actions: a turn opens (Open) or ends (Close); a child agent comes   *)
(* or goes (Kids); the person stops an AI (Stop) or prompts it again       *)
(* (Prompt); its session breaks (Break) or is mended (Mend); a new AI is   *)
(* added (AddAI); an AI turns kinds off or on                              *)
(* (Mask); time passes (Tick); and an                                      *)
(* AI that is not working is given what waits for it (Give: at the start  *)
(* of its next turn, or woken for a new AI).                               *)
(*                                                                         *)
(* The rules kept: a change never goes to the AI it is about             *)
(* (NeverToSelf); a kind an AI turned off is never held for it (Filtered);*)
(* an AI going between working and idle is held once per recipient, its   *)
(* latest change (OnePerFriend); a stop is real news, held as it comes;   *)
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
(* though turned off, flips held one by one, a stopped AI told as idle (the *)
(* turn its stop cut told as a turn ending), a stop told as a turn ending, *)
(* a broken session told as a turn ending. Bound to the code by            *)
(* FriendPushTrace.tla, whose                                              *)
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
    Stops,      \* TRUE: the person's stop and a session breaking are in the instance (FriendPushStop.cfg, the traces)
    None

ASSUME Starting \subseteq AIs /\ Window \in Nat \ {0} /\ MaxHeld \in Nat \ {0} /\ Stops \in BOOLEAN

\* The kinds this model tells: a turn starting and ending, a session breaking, going off duty, the person's stop and its
\* end, a new AI. The model drives every one but off-duty, which is held as session-broke is.
Told == {"working", "turn-ended", "session-broke", "off-duty", "stopped"}
\* The flips: a friend going between working and idle, held once per recipient (Hold). Every other kind is real news.
Flips == {"working", "turn-ended"}
Kinds == Told \cup {"ai-added"}
Event == [k : Told, a : AIs]

ASSUME MaskKinds \subseteq Kinds

VARIABLES present, st, kids, stopped, down, off, held, first, joined, clock

vars == <<present, st, kids, stopped, down, off, held, first, joined, clock>>

\* The faults, for the reversed witnesses: each drops one rule of the design.
\*   "mid"   a note given though the AI's turn runs
\*   "pips"  a child agent coming or going told as the AI starting or stopping work
\*   "self"  a change held for the AI it is about too
\*   "early" held changes given before the oldest is a window old
\*   "unfiltered" a change held whatever kinds the recipient turned off
\*   "piled" each turn starting or ending held as its own change, never one per AI
\*   "stopIdle"   a stopped AI's turn ending, or its last child ending, told as a turn ending (the code before
\*                2026-12-11: "emma stopped working." for Glenn's stop)
\*   "stopTurn"   the person's stop told as a turn ending
\*   "brokeTurn"  a session breaking told as a turn ending

TypeOK ==
    /\ present \subseteq AIs
    /\ st \in [AIs -> {"idle", "working"}]
    /\ kids \in [AIs -> 0..1]
    /\ stopped \in [AIs -> BOOLEAN]
    /\ down \in [AIs -> BOOLEAN]
    /\ off \in [AIs -> SUBSET MaskKinds]
    /\ \A r \in AIs : held[r] \in Seq(Event) /\ Len(held[r]) <= MaxHeld
    /\ first \in [AIs -> 0..MaxClock]
    /\ \A r \in AIs : joined[r] \in Seq(AIs)
    /\ clock \in 0..MaxClock

Init ==
    /\ present = Starting
    /\ st = [r \in AIs |-> "idle"]
    /\ kids = [r \in AIs |-> 0]
    /\ stopped = [r \in AIs |-> FALSE]
    /\ down = [r \in AIs |-> FALSE]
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
    LET c == IF "piled" \in F \/ e.k \notin Flips THEN h ELSE SelectSeq(h, LAMBDA x : x.k \notin Flips \/ x.a /= e.a)
    IN IF Len(c) >= MaxHeld THEN Append(Tail(c), e) ELSE Append(c, e)

Emit(F, a, k) ==
    /\ held' = [r \in AIs |-> IF r \in To(F, a, k) THEN Hold(F, held[r], [k |-> k, a |-> a]) ELSE held[r]]
    /\ first' = [r \in AIs |-> IF r \in To(F, a, k) /\ held[r] = <<>> THEN clock ELSE first[r]]

\* What friends see of an AI: working while its turn runs or a child of it works (the strip's Busy is working too).
Shown(a) == st[a] = "working" \/ kids[a] > 0

\* What friends read of a stopped AI is stopped, whatever runs: nothing of its work is told while it is (with "stopIdle",
\* the code before: its turn and children told as if it were not stopped).
Quiet(F, a) == stopped[a] /\ "stopIdle" \notin F

\* A turn opening or ending is told only where it changes what friends see: with a child at work it was working already.
\* Only the person's prompt opens a turn of a stopped AI (Prompt, then Open); a broken session opens none.
Open(F, a) ==
    /\ a \in present /\ st[a] = "idle" /\ ~stopped[a] /\ ~down[a]
    /\ st' = [st EXCEPT ![a] = "working"]
    /\ IF kids[a] = 0 THEN Emit(F, a, "working") ELSE UNCHANGED <<held, first>>
    /\ UNCHANGED <<present, kids, stopped, down, off, joined, clock>>

\* A turn ends: by itself, or the one the person's stop cut, which is no turn ending (Quiet).
Close(F, a) ==
    /\ a \in present /\ st[a] = "working"
    /\ st' = [st EXCEPT ![a] = "idle"]
    /\ IF kids[a] = 0 /\ ~Quiet(F, a) THEN Emit(F, a, "turn-ended") ELSE UNCHANGED <<held, first>>
    /\ UNCHANGED <<present, kids, stopped, down, off, joined, clock>>

\* The person stops an AI (Command-Escape, /stop, /stop all, its last tab closed: Hub::blankSlate): stopped is told, alone,
\* whatever ran. With "stopTurn", told as a turn ending.
Stop(F, a) ==
    /\ a \in present /\ ~stopped[a]
    /\ stopped' = [stopped EXCEPT ![a] = TRUE]
    /\ Emit(F, a, IF "stopTurn" \in F THEN "turn-ended" ELSE "stopped")
    /\ UNCHANGED <<present, st, kids, down, off, joined, clock>>

\* The person prompts it again once its stopped work is done: its stop is over, told as stopped; the turn the prompt opens
\* is Open's.
Prompt(F, a) ==
    /\ a \in present /\ stopped[a] /\ ~down[a] /\ st[a] = "idle" /\ kids[a] = 0
    /\ stopped' = [stopped EXCEPT ![a] = FALSE]
    /\ Emit(F, a, "stopped")
    /\ UNCHANGED <<present, st, kids, down, off, joined, clock>>

\* Its session breaks (a driver down, its account signed out): session-broke, never a turn ending (with "brokeTurn",
\* told as one), and the turn it had is gone (its children, as the harness last said, are left as they were). A stopped
\* AI reads as stopped, so this is told only of one that is not.
Break(F, a) ==
    /\ a \in present /\ ~down[a] /\ ~stopped[a]
    /\ down' = [down EXCEPT ![a] = TRUE]
    /\ st' = [st EXCEPT ![a] = "idle"]
    /\ Emit(F, a, IF "brokeTurn" \in F THEN "turn-ended" ELSE "session-broke")
    /\ UNCHANGED <<present, kids, stopped, off, joined, clock>>

\* Mended: back online (the online kind, not told in this model).
Mend(a) ==
    /\ a \in present /\ down[a]
    /\ down' = [down EXCEPT ![a] = FALSE]
    /\ UNCHANGED <<present, st, kids, stopped, off, held, first, joined, clock>>

\* A child agent comes or goes: the window's pips change, and nothing is told (Glenn: never push on pips), unless it
\* changes what friends see: a background child starting with no turn running (idle to Busy) is starting work, and
\* the last one ending (Busy to idle) is stopping it. With "pips", every child that comes is told, its turn running or
\* not.
Kids(F, a, n) ==
    /\ a \in present /\ n /= kids[a] /\ ~down[a]
    /\ kids' = [kids EXCEPT ![a] = n]
    /\ IF Quiet(F, a) THEN UNCHANGED <<held, first>>
       ELSE IF "pips" \in F /\ n > kids[a] THEN Emit(F, a, "working")
       ELSE IF st[a] = "idle" /\ kids[a] = 0 THEN Emit(F, a, "working")
       ELSE IF st[a] = "idle" /\ n = 0 THEN Emit(F, a, "turn-ended")
       ELSE UNCHANGED <<held, first>>
    /\ UNCHANGED <<present, st, stopped, down, off, joined, clock>>

\* A new AI: its own note, never coalesced, for every AI that has ai-added on.
AddAI(F, n) ==
    /\ n \in AIs \ present
    /\ present' = present \cup {n}
    /\ joined' = [r \in AIs |->
                    IF r \in present /\ ("unfiltered" \in F \/ "ai-added" \notin off[r])
                    THEN Append(joined[r], n) ELSE joined[r]]
    /\ UNCHANGED <<st, kids, stopped, down, off, held, first, clock>>

\* An AI sets the kinds it has off (nexus_bus_status notify); what it holds of a kind turned off goes.
Mask(a, K) ==
    /\ a \in present /\ K \subseteq MaskKinds /\ K /= off[a]
    /\ off' = [off EXCEPT ![a] = K]
    /\ held' = [held EXCEPT ![a] = SelectSeq(held[a], LAMBDA e : e.k \notin K)]
    /\ first' = IF held'[a] = <<>> THEN [first EXCEPT ![a] = 0] ELSE first
    /\ joined' = [joined EXCEPT ![a] = IF "ai-added" \in K THEN <<>> ELSE joined[a]]
    /\ UNCHANGED <<present, st, kids, stopped, down, clock>>

Tick ==
    /\ clock < MaxClock
    /\ clock' = clock + 1
    /\ UNCHANGED <<present, st, kids, stopped, down, off, held, first, joined>>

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
    /\ UNCHANGED <<present, st, kids, stopped, down, off, clock>>

NextWith(F) ==
    \/ \E a \in AIs : Open(F, a) \/ Close(F, a) \/ AddAI(F, a) \/ Give(F, a)
    \/ Stops /\ \E a \in AIs : Stop(F, a) \/ Prompt(F, a) \/ Break(F, a) \/ Mend(a)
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
StopIdleSpec == Init /\ [][NextWith({"stopIdle"})]_vars
StopTurnSpec == Init /\ [][NextWith({"stopTurn"})]_vars
BrokeTurnSpec == Init /\ [][NextWith({"brokeTurn"})]_vars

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

\* At most one flip about each AI's work held for a recipient: its latest state. A stop and its end are real news.
OnePerFriend == \A r \in AIs : \A i, j \in 1..Len(held[r]) :
                    (i /= j /\ held[r][i].k \in Flips /\ held[r][j].k \in Flips) => held[r][i].a /= held[r][j].a

\* A turn ending about `a` newly held for r in this step.
NewTurnEnded(r, a) ==
    \E i \in 1..Len(held'[r]) : /\ held'[r][i] = [k |-> "turn-ended", a |-> a]
                                /\ \A j \in 1..Len(held[r]) : held[r][j] /= held'[r][i]

\* An AI the person stopped, or stops in this step, is never told as a turn ending: the stop is told as stopped, and
\* the turn and children it ends are no news (Glenn, 2026-12-10: a stop read as "emma stopped working.").
StopNotTurnEnded == [][\A a \in AIs : (stopped[a] \/ stopped'[a]) => \A r \in AIs : ~NewTurnEnded(r, a)]_vars

\* A session breaking is session-broke, never a turn ending.
BrokeNotTurnEnded == [][\A a \in AIs : (~down[a] /\ down'[a]) => \A r \in AIs : ~NewTurnEnded(r, a)]_vars

\* A child coming or going that leaves what friends see as it was holds nothing.
PipsQuiet == [][\A a \in AIs : (kids'[a] /= kids[a] /\ st[a] = "working") => (held' = held /\ joined' = joined)]_vars

\* A new AI's note reaches every AI it waits for (given, or the AI turned ai-added off), once its turns return to
\* idle (background children between turns do not starve delivery).
JoinedGiven == \A r \in AIs : ([]<>(st[r] = "idle")) => (joined[r] /= <<>> ~> joined[r] = <<>>)
=============================================================================
