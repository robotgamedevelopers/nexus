---------------------------- MODULE CoreLinkEpochTrace ----------------------------
(* Trace validation for CoreLinkEpoch.tla: TLC checks one run of the real link (core/tests/link_epoch_walk.cpp: two
 * nexus::core::link::Session under the real AES-256-OCB and FileEpochStore, at counter_bits = CBits, with restarts,
 * delays, drops and replays) against CoreLinkEpoch's invariants, with CoreLinkLayout's arithmetic:
 *   NoNonceReuse           every sequence a side seals is above all that side sealed before, in any of its runs, and
 *                          its counter is 1..MaxCtr (the layout: no counter 0, no wrap into the epoch)
 *   NoReplayAcrossRestart  no packet is taken in twice by a side, across its restarts
 *   ReconnectAfterRestart  after every restart, before the next, the two sides are linked to each other's current
 *                          runs (the walk gives each restart 60 rounds, 3 s of its clock; the code needs one heartbeat)
 *   NoNonceTwice           no <<side, seq>> is sealed twice, across restarts and store faults (the pairing key is one)
 *   OpensAsModelled        each open is CoreLinkEpoch's Opened: taken exactly when the side's file is this key's,
 *                          or at the side's first open (its key new); refused for a deleted or another key's file
 *   DownSealsNothing       a side whose last open was refused seals nothing
 * A record is [op, side, seq, uid, taken, linked]: "tx" a sequence sealed, "rx" a packet offered (uid names it, the
 * same for a replay) and whether it was taken in, "restart" a new run of a side, "link" the sides coming to be linked
 * to each other's current runs or ceasing to be (linked says which), "open" a FileEpochStore::open (taken: opened),
 * "fault" the walk deleting a side's epoch file (uid 1) or putting another key's in its place (uid 2) between runs,
 * "restore" the walk putting back the bytes it took, "start" and "end".
 * The planted faults (core/tests/CMakeLists.txt) must each break one: noepoch NoNonceReuse, nofloor
 * NoReplayAcrossRestart, nonudge ReconnectAfterRestart, oldopen NoNonceTwice. *)
EXTENDS Integers, Sequences, FiniteSets, CoreLinkLayout, CoreLinkEpochTraceData

VARIABLES cursor, maxSent, took, layoutOk, reuseSeen, replaySeen,
          file, opened, down, sent, twiceSeen, openBad, downSent

vars == <<cursor, maxSent, took, layoutOk, reuseSeen, replaySeen, file, opened, down, sent, twiceSeen, openBad, downSent>>

Sides == {"c", "s"}

Init ==
    /\ cursor = 1
    /\ maxSent = [p \in Sides |-> -1]
    /\ took = [p \in Sides |-> {}]
    /\ layoutOk = (Trace[1].op = "start")
    /\ reuseSeen = FALSE
    /\ replaySeen = FALSE
    /\ file = [p \in Sides |-> "missing"] /\ opened = [p \in Sides |-> FALSE] /\ down = [p \in Sides |-> FALSE]
    /\ sent = {} /\ twiceSeen = FALSE /\ openBad = FALSE /\ downSent = FALSE

Step(r) ==
    /\ maxSent' = IF r.op = "tx" THEN [maxSent EXCEPT ![r.side] = IF r.seq > @ THEN r.seq ELSE @] ELSE maxSent
    /\ reuseSeen' = (reuseSeen \/ (r.op = "tx" /\ r.seq <= maxSent[r.side]))
    /\ layoutOk' = (layoutOk /\ (r.op = "tx" => CtrOf(r.seq) \in 1..MaxCtr)
                             /\ r.op \in {"tx", "rx", "restart", "link", "end", "open", "fault", "restore"}
                             /\ (r.op = "fault" => r.uid \in {1, 2}))
    /\ took' = IF r.op = "rx" /\ r.taken THEN [took EXCEPT ![r.side] = @ \cup {r.uid}] ELSE took
    /\ replaySeen' = (replaySeen \/ (r.op = "rx" /\ r.taken /\ r.uid \in took[r.side]))
    /\ sent' = IF r.op = "tx" THEN sent \cup {<<r.side, r.seq>>} ELSE sent
    /\ twiceSeen' = (twiceSeen \/ (r.op = "tx" /\ <<r.side, r.seq>> \in sent))
    /\ downSent' = (downSent \/ (r.op = "tx" /\ down[r.side]))
    /\ openBad' = (openBad \/ (r.op = "open" /\ r.taken # (file[r.side] = "ok" \/ ~opened[r.side])))
    /\ file' = CASE r.op = "fault" -> [file EXCEPT ![r.side] = IF r.uid = 1 THEN "missing" ELSE "foreign"]
                [] r.op = "restore" \/ (r.op = "open" /\ r.taken) -> [file EXCEPT ![r.side] = "ok"]
                [] OTHER -> file
    /\ opened' = IF r.op = "open" THEN [opened EXCEPT ![r.side] = TRUE] ELSE opened
    /\ down' = IF r.op = "open" THEN [down EXCEPT ![r.side] = ~r.taken] ELSE down

TraceNext ==
    IF cursor < Len(Trace)
    THEN /\ cursor' = cursor + 1
         /\ Step(Trace[cursor'])
    ELSE UNCHANGED vars

TraceSpec == Init /\ [][TraceNext]_vars

LayoutOK == layoutOk
NoNonceReuse == ~reuseSeen
NoReplayAcrossRestart == ~replaySeen
NoNonceTwice == ~twiceSeen
OpensAsModelled == ~openBad
DownSealsNothing == ~downSent
\* Every restart is followed by a linked record before the next restart (the walk gives each restart 60 rounds).
NextRestart(i) == LET later == {k \in (i + 1)..Len(Trace) : Trace[k].op = "restart"}
                  IN IF later = {} THEN Len(Trace) + 1 ELSE CHOOSE k \in later : \A m \in later : k <= m
ReconnectAfterRestart ==
    cursor = Len(Trace) =>
        \A i \in 1..Len(Trace) : Trace[i].op = "restart" => \E j \in (i + 1)..(NextRestart(i) - 1) : Trace[j].linked
=============================================================================
