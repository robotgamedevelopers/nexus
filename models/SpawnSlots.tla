----------------------------- MODULE SpawnSlots -----------------------------
\* A Muse AI's sub-agent slots as the rpc driver keeps them (drivers/rpc/nexus_rpc/spawn_slots.py SpawnSlots;
\* backends.muse_slots, muse_turn, muse): who holds them, a refused spawn, and the line that tells the AI one is free.
\*
\* Muse 1.4.25 holds one of the root's execution slots for every sub-agent not resultReady or closed, the root's own
\* among Cap, and refuses a spawn with root_capacity_exhausted while all are held (MuseRoster.tla). Its refusal names
\* neither the holders nor when one frees. The driver now keeps the holders (held), answers a refusal in the turn with
\* them, and owes the AI one line once a holder ends after a refusal: said in the running turn when the turn takes it
\* (Free with said), else at the start of its next turn (Start with said), else kept for the turn after that. A new host
\* (Restart) starts after the driver closed every sub-agent (muse_sweep), so a refused AI's slots are all free then.
\*
\* A holder Muse no longer knows (a sub-agent tool call naming it answered target_missing: Disown, spawn_slots.disowned)
\* leaves held: it runs nothing, and the readout no longer shows it live (an AI's 27 children read accepted for 11 hours
\* on 2026-12-08). Whether Muse still counts it against Cap is Muse's: a refusal may come while it is gone (Refuse
\* counts gone), and a spawn may be admitted as if it were not (Spawn does not). No free-slot line is owed for it, as
\* no slot is known to have freed. gone is the children Muse disowned on this host (a new host's sweep closes them),
\* kept by the model; DisownedNotHeld says none of them is held (KeptSpec, the driver before this, held them:
\* WSpawnSlotsKept).
\*
\* The code's state is held, refused (a refusal the AI has not been told is over) and notice (the free-slot line owed to
\* the next turn); inTurn is whether a turn runs. waiting and owed are what the AI is owed, kept by the model alone:
\* waiting, refused and no slot freed since; owed, a slot freed since and the AI not told. Known says the code's state
\* is exactly that: no lost line, and no line for a slot that did not free.
\*
\* The stuck session (Aurora, 2026-12-21: after Muse resumed her session from an older checkpoint, each spawn whose
\* reused id collided with an owner it still held failed with "owner attempt predecessor conflicts with the durable
\* admission", spawn_slots.CONFLICT, and kept one of the root's slots for good). The AI is told to stop spawning and ask
\* the person for a fresh session when, and only when, a spawn of its own failed with those words on this host
\* (Conflict), and once a host: said in the running turn when the turn takes the line (Conflict with said), else owed to
\* the next turn on this host (Start with told), else to the one after. A new host (Restart) knows nothing of the last
\* one's: a line still owed is lost with its host, and the next spawn that fails says it again. stuck is the code's
\* state (SpawnSlots.stuck: "no", "owed", "said"); seen and lines are the model's own, whether a spawn failed with the
\* conflict on this host and how often the line was said on it. SaidOnce and SaidOnSight say what the line may do, and
\* StuckKnown that the code's state is exactly that; StuckTold, that a line owed is said unless its host ends first.
\* Nothing else says the line: what the driver reads of the session's log before a resume (its turn count gone down,
\* admissions never started) goes to the driver's log alone (UnseenSpec is the driver that owed the line from that
\* read: WSpawnSlotsUnseen; TwiceSpec the one that says it at every failed spawn: WSpawnSlotsTwice).
\*
\* On a host that saw the conflict each spawn keeps one more slot, so "you can spawn again" is never said there: the
\* conflict drops a free-slot line owed, and a holder's end after it clears the refusal and owes nothing (Conflict,
\* Free). Known holds with that: the model's waiting and owed are what the AI is still owed.
\*
\* Bound to the code by drivers/rpc/spawn_slots_walk.py (SpawnSlotsTrace.tla).
EXTENDS Naturals, FiniteSets

CONSTANTS Kids, Cap, MaxSteps

VARIABLES held, refused, notice, inTurn, waiting, owed, steps, gone, stuck, seen, lines

vars == <<held, refused, notice, inTurn, waiting, owed, steps, gone, stuck, seen, lines>>

\* The stuck line's state on this host: not owed, owed to the next turn, said.
Stuck == {"no", "owed", "said"}

\* The slots in use: the holders and the root's own.
Used == Cardinality(held) + 1

TypeOK ==
    /\ held \subseteq Kids /\ refused \in BOOLEAN /\ notice \in BOOLEAN /\ inTurn \in BOOLEAN
    /\ waiting \in BOOLEAN /\ owed \in BOOLEAN /\ steps \in 0..MaxSteps /\ gone \subseteq Kids
    /\ stuck \in Stuck /\ seen \in BOOLEAN /\ lines \in 0..MaxSteps

Init ==
    /\ held = {} /\ refused = FALSE /\ notice = FALSE /\ inTurn = FALSE /\ waiting = FALSE /\ owed = FALSE
    /\ steps = 0 /\ gone = {} /\ stuck = "no" /\ seen = FALSE /\ lines = 0

\* Muse admits a spawn of k (the AI's, or a sub-agent's of its own) while a slot is free.
Spawn(k) ==
    /\ steps < MaxSteps /\ k \notin held /\ k \notin gone /\ Used < Cap
    /\ held' = held \cup {k} /\ steps' = steps + 1
    /\ UNCHANGED <<refused, notice, inTurn, waiting, owed, gone, stuck, seen, lines>>

\* Muse refuses the AI's spawn, root_capacity_exhausted: the driver steers the readout into the turn. A line owed
\* before is moot: the AI has just learned the slots are full again.
Refuse ==
    /\ steps < MaxSteps /\ inTurn /\ Used + Cardinality(gone) >= Cap
    /\ refused' = TRUE /\ notice' = FALSE /\ waiting' = TRUE /\ owed' = FALSE /\ steps' = steps + 1
    /\ UNCHANGED <<held, inTurn, gone, stuck, seen, lines>>

\* Holder k ends (resultReady or closed). After a refusal the AI is owed the free-slot line: said, the running turn
\* took it in; else it waits for the next turn. On a host that saw the conflict the refusal is over and nothing is
\* owed: a spawn there would only keep one more slot.
Free(k, said) ==
    /\ k \in held /\ (said => inTurn /\ refused /\ stuck = "no")
    /\ held' = held \ {k} /\ refused' = FALSE
    /\ notice' = (IF refused THEN ~said /\ stuck = "no" ELSE notice)
    /\ waiting' = FALSE /\ owed' = ((owed \/ waiting) /\ ~said /\ stuck = "no")
    /\ UNCHANGED <<inTurn, steps, gone, stuck, seen, lines>>

\* A spawn of the AI's fails with Muse's admission conflict, in a turn or with none open. The first on this host owes
\* the AI the stuck line: said, the running turn took it in; else it waits for the next turn on this host. Any later
\* one says nothing. A free-slot line owed is dropped. `once` is this driver; FALSE is the driver that says the line at
\* every such failure (TwiceSpec).
ConflictWith(said, once) ==
    /\ steps < MaxSteps /\ (said => inTurn /\ (once => stuck = "no"))
    /\ stuck' = (IF said THEN "said" ELSE IF stuck = "no" THEN "owed" ELSE stuck)
    /\ seen' = TRUE /\ lines' = (IF said THEN lines + 1 ELSE lines)
    /\ notice' = FALSE /\ owed' = FALSE /\ steps' = steps + 1
    /\ UNCHANGED <<held, refused, inTurn, waiting, gone>>

Conflict(said) == ConflictWith(said, TRUE)

\* A turn starts (the AI's prompt, or Muse's own with its sub-agents' results); an owed line is steered into it, and
\* said is whether it took it in. So is the stuck line this host owes, and told is whether the turn took that in.
Start(said, told) ==
    /\ ~inTurn /\ inTurn' = TRUE /\ (said => notice) /\ (told => stuck = "owed")
    /\ notice' = (notice /\ ~said) /\ owed' = (owed /\ ~said)
    /\ stuck' = (IF told THEN "said" ELSE stuck) /\ lines' = (IF told THEN lines + 1 ELSE lines)
    /\ UNCHANGED <<held, refused, waiting, steps, gone, seen>>

Finish ==
    inTurn /\ inTurn' = FALSE /\ UNCHANGED <<held, refused, notice, waiting, owed, steps, gone, stuck, seen, lines>>

\* A sub-agent tool call naming holder k is answered target_missing: k leaves held, and nothing is owed for it.
Disown(k) ==
    /\ k \in held
    /\ held' = held \ {k} /\ gone' = gone \cup {k}
    /\ UNCHANGED <<refused, notice, inTurn, waiting, owed, steps, stuck, seen, lines>>

\* A new host, after the driver closed every sub-agent of the last (muse_sweep). What the last host saw of a stuck
\* session, and a stuck line it still owed, end with it. `settled` is the stuck line owed at the host's start from the
\* read of the session's log alone: never, in this driver (UnseenSpec is the one that did).
RestartWith(settled) ==
    /\ steps < MaxSteps /\ ~inTurn
    /\ held' = {} /\ refused' = FALSE /\ notice' = (notice \/ refused)
    /\ waiting' = FALSE /\ owed' = (owed \/ waiting) /\ steps' = steps + 1 /\ gone' = {}
    /\ stuck' = (IF settled THEN "owed" ELSE "no") /\ seen' = FALSE /\ lines' = 0
    /\ UNCHANGED inTurn

Restart == RestartWith(FALSE)

Next ==
    \/ \E k \in Kids : Spawn(k) \/ Disown(k) \/ \E said \in BOOLEAN : Free(k, said)
    \/ Refuse \/ \E said, told \in BOOLEAN : Start(said, told)
    \/ \E said \in BOOLEAN : Conflict(said)
    \/ Finish \/ Restart

\* Muse refuses a steer only into a turn that has already ended, so some turn takes the line: strong fairness, for the
\* free-slot line and for the stuck line (a turn never has both to take: StuckKnown).
Spec == Init /\ [][Next]_vars /\ SF_vars(Start(TRUE, FALSE)) /\ SF_vars(Start(FALSE, TRUE)) /\ WF_vars(Finish)

\* The model's safety, without fairness (SpawnSlotsTrace.tla checks a finite trace under it).
SafeSpec == Init /\ [][Next]_vars

\* The code's state is what the AI is owed: a refusal stands exactly while no slot freed since, and the free-slot line
\* is kept exactly while a slot freed and the AI has not been told.
Known == refused = waiting /\ notice = owed

\* A child Muse no longer knows is never shown holding a slot.
DisownedNotHeld == held \cap gone = {}

\* A line owed is said: the AI never has to poll.
Told == [](owed => <>(~owed))

\* The stuck line is said at most once a host.
SaidOnce == lines <= 1

\* The stuck line is said only on a host where a spawn failed with the conflict: never from anything else.
SaidOnSight == lines > 0 => seen

\* The code's stuck is exactly what this host saw and said; and while it stands no free-slot line is owed.
StuckKnown ==
    /\ (stuck # "no") = seen /\ (stuck = "said") = (lines > 0)
    /\ stuck # "no" => ~notice /\ ~owed

\* A stuck line owed is said, unless its host ends first (a new host starts with none owed).
StuckTold == [](stuck = "owed" => <>(stuck # "owed"))

\* The driver before this model: it read no refusal (refused stays FALSE), so nothing was ever owed to the AI that it
\* kept (WSpawnSlotsDeaf).
RefuseDeaf ==
    /\ steps < MaxSteps /\ inTurn /\ Used >= Cap
    /\ waiting' = TRUE /\ owed' = FALSE /\ steps' = steps + 1
    /\ UNCHANGED <<held, refused, notice, inTurn, gone, stuck, seen, lines>>

DeafSpec ==
    Init /\ [][\E k \in Kids : Spawn(k) \/ Free(k, FALSE) \/ RefuseDeaf \/ Start(FALSE, FALSE) \/ Finish]_vars

\* A driver that tells the AI only in a running turn: a slot that frees between turns clears the refusal and drops
\* the line (WSpawnSlotsLost).
FreeLost(k) ==
    /\ k \in held /\ ~inTurn
    /\ held' = held \ {k} /\ refused' = FALSE /\ UNCHANGED notice
    /\ waiting' = FALSE /\ owed' = (owed \/ waiting)
    /\ UNCHANGED <<inTurn, steps, gone, stuck, seen, lines>>

LostSpec == Init /\ [][\E k \in Kids : Spawn(k) \/ FreeLost(k) \/ Refuse \/ Start(FALSE, FALSE) \/ Finish]_vars

\* The driver before Disown: a holder Muse answered target_missing stays held, its item's last status shown live
\* (WSpawnSlotsKept).
DisownKept(k) ==
    /\ k \in held /\ k \notin gone
    /\ gone' = gone \cup {k}
    /\ UNCHANGED <<held, refused, notice, inTurn, waiting, owed, steps, stuck, seen, lines>>

KeptSpec ==
    Init /\ [][\E k \in Kids : Spawn(k) \/ DisownKept(k) \/ Free(k, FALSE) \/ Refuse \/ Start(FALSE, FALSE)
                \/ Finish]_vars

\* A driver that says the stuck line at every spawn that fails with the conflict, not once a host (WSpawnSlotsTwice):
\* SaidOnce rejects it.
TwiceSpec ==
    Init /\ [][(\E said \in BOOLEAN : ConflictWith(said, FALSE)) \/ (\E told \in BOOLEAN : Start(FALSE, told))
                \/ Finish]_vars

\* The driver of this change's third round, which owed the stuck line at a host's start from its read of the session's
\* log (the turn count gone down, or a count of admissions never started), with no conflict seen
\* (WSpawnSlotsUnseen): SaidOnSight rejects it.
UnseenSpec ==
    Init /\ [][RestartWith(TRUE) \/ (\E told \in BOOLEAN : Start(FALSE, told)) \/ Finish]_vars
=============================================================================
