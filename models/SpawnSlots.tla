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
\* leaves held: it runs nothing, and v1 drops it from both readouts, the count and the labels
\* (drivers/rpc/nexus_rpc/backends.py MuseAgents.update, spawn_slots.py SpawnSlots.update; drivers/rpc/test_driver.py
\* test_muse_counts_no_child_it_answers_target_missing_for). No free-slot line is owed for it, as no slot is known to
\* have freed. gone is the children Muse disowned on this host (a new host's sweep closes them), kept by the model but
\* counted nowhere, by Spawn or by Refuse, as v1's code counts it nowhere; DisownedNotHeld says none of them is held
\* (KeptSpec, the driver before this, held them: WSpawnSlotsKept).
\*
\* The code's state is held, refused (a refusal the AI has not been told is over) and notice (the free-slot line owed to
\* the next turn); inTurn is whether a turn runs. waiting and owed are what the AI is owed, kept by the model alone:
\* waiting, refused and no slot freed since; owed, a slot freed since and the AI not told. Known says the code's state
\* is exactly that: no lost line, and no line for a slot that did not free.
\*
\* Bound to the code by drivers/rpc/spawn_slots_walk.py (SpawnSlotsTrace.tla).
EXTENDS Naturals, FiniteSets

CONSTANTS Kids, Cap, MaxSteps

VARIABLES held, refused, notice, inTurn, waiting, owed, steps, gone

vars == <<held, refused, notice, inTurn, waiting, owed, steps, gone>>

\* The slots in use: the holders and the root's own.
Used == Cardinality(held) + 1

TypeOK ==
    /\ held \subseteq Kids /\ refused \in BOOLEAN /\ notice \in BOOLEAN /\ inTurn \in BOOLEAN
    /\ waiting \in BOOLEAN /\ owed \in BOOLEAN /\ steps \in 0..MaxSteps /\ gone \subseteq Kids

Init ==
    /\ held = {} /\ refused = FALSE /\ notice = FALSE /\ inTurn = FALSE /\ waiting = FALSE /\ owed = FALSE
    /\ steps = 0 /\ gone = {}

\* Muse admits a spawn of k (the AI's, or a sub-agent's of its own) while a slot is free.
Spawn(k) ==
    /\ steps < MaxSteps /\ k \notin held /\ k \notin gone /\ Used < Cap
    /\ held' = held \cup {k} /\ steps' = steps + 1
    /\ UNCHANGED <<refused, notice, inTurn, waiting, owed, gone>>

\* Muse refuses the AI's spawn, root_capacity_exhausted: the driver steers the readout into the turn. A line owed
\* before is moot: the AI has just learned the slots are full again.
Refuse ==
    /\ steps < MaxSteps /\ inTurn /\ Used >= Cap
    /\ refused' = TRUE /\ notice' = FALSE /\ waiting' = TRUE /\ owed' = FALSE /\ steps' = steps + 1
    /\ UNCHANGED <<held, inTurn, gone>>

\* Holder k ends (resultReady or closed). After a refusal the AI is owed the free-slot line: said, the running turn
\* took it in; else it waits for the next turn.
Free(k, said) ==
    /\ k \in held /\ (said => inTurn /\ refused)
    /\ held' = held \ {k} /\ refused' = FALSE
    /\ notice' = IF refused THEN ~said ELSE notice
    /\ waiting' = FALSE /\ owed' = ((owed \/ waiting) /\ ~said)
    /\ UNCHANGED <<inTurn, steps, gone>>

\* A turn starts (the AI's prompt, or Muse's own with its sub-agents' results); an owed line is steered into it, and
\* said is whether it took it in.
Start(said) ==
    /\ ~inTurn /\ inTurn' = TRUE /\ (said => notice)
    /\ notice' = (notice /\ ~said) /\ owed' = (owed /\ ~said)
    /\ UNCHANGED <<held, refused, waiting, steps, gone>>

Finish == inTurn /\ inTurn' = FALSE /\ UNCHANGED <<held, refused, notice, waiting, owed, steps, gone>>

\* A sub-agent tool call naming holder k is answered target_missing: k leaves held, and nothing is owed for it.
Disown(k) ==
    /\ k \in held
    /\ held' = held \ {k} /\ gone' = gone \cup {k}
    /\ UNCHANGED <<refused, notice, inTurn, waiting, owed, steps>>

\* A new host, after the driver closed every sub-agent of the last (muse_sweep).
Restart ==
    /\ steps < MaxSteps /\ ~inTurn
    /\ held' = {} /\ refused' = FALSE /\ notice' = (notice \/ refused)
    /\ waiting' = FALSE /\ owed' = (owed \/ waiting) /\ steps' = steps + 1 /\ gone' = {}
    /\ UNCHANGED inTurn

Next ==
    \/ \E k \in Kids : Spawn(k) \/ Disown(k) \/ \E said \in BOOLEAN : Free(k, said)
    \/ Refuse \/ \E said \in BOOLEAN : Start(said)
    \/ Finish \/ Restart

\* Muse refuses a steer only into a turn that has already ended, so some turn takes the line: strong fairness.
Spec == Init /\ [][Next]_vars /\ SF_vars(Start(TRUE)) /\ WF_vars(Finish)

\* The model's safety, without fairness (SpawnSlotsTrace.tla checks a finite trace under it).
SafeSpec == Init /\ [][Next]_vars

\* The code's state is what the AI is owed: a refusal stands exactly while no slot freed since, and the free-slot line
\* is kept exactly while a slot freed and the AI has not been told.
Known == refused = waiting /\ notice = owed

\* A child Muse no longer knows is never shown holding a slot.
DisownedNotHeld == held \cap gone = {}

\* A line owed is said: the AI never has to poll.
Told == [](owed => <>(~owed))

\* The driver before this model: it read no refusal (refused stays FALSE), so nothing was ever owed to the AI that it
\* kept (WSpawnSlotsDeaf).
RefuseDeaf ==
    /\ steps < MaxSteps /\ inTurn /\ Used >= Cap
    /\ waiting' = TRUE /\ owed' = FALSE /\ steps' = steps + 1
    /\ UNCHANGED <<held, refused, notice, inTurn, gone>>

DeafSpec == Init /\ [][\E k \in Kids : Spawn(k) \/ Free(k, FALSE) \/ RefuseDeaf \/ Start(FALSE) \/ Finish]_vars

\* A driver that tells the AI only in a running turn: a slot that frees between turns clears the refusal and drops
\* the line (WSpawnSlotsLost).
FreeLost(k) ==
    /\ k \in held /\ ~inTurn
    /\ held' = held \ {k} /\ refused' = FALSE /\ UNCHANGED notice
    /\ waiting' = FALSE /\ owed' = (owed \/ waiting)
    /\ UNCHANGED <<inTurn, steps, gone>>

LostSpec == Init /\ [][\E k \in Kids : Spawn(k) \/ FreeLost(k) \/ Refuse \/ Start(FALSE) \/ Finish]_vars

\* The driver before Disown: a holder Muse answered target_missing stays held, its item's last status shown live
\* (WSpawnSlotsKept).
DisownKept(k) ==
    /\ k \in held /\ k \notin gone
    /\ gone' = gone \cup {k}
    /\ UNCHANGED <<held, refused, notice, inTurn, waiting, owed, steps>>

KeptSpec == Init /\ [][\E k \in Kids : Spawn(k) \/ DisownKept(k) \/ Free(k, FALSE) \/ Refuse \/ Start(FALSE) \/ Finish]_vars
=============================================================================
