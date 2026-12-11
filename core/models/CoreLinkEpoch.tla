---------------------------- MODULE CoreLinkEpoch ----------------------------
(* nexus core layer 4 across restarts (core/link/session.cpp, link.h; the v2 review's core H7 and security H1).
 *
 * Two peers, a client "c" and a server "s", share one key for good. Each sends with the layout of
 * CoreLinkLayout.tla: epoch << CBits | counter, the counter from 1. An epoch comes from the side's store, which only
 * rises and is durable before the epoch is used (FileEpochStore); a used-up counter takes a new epoch, never a wrap.
 * A receiver judges the epoch before the window: a packet of an epoch it has not taken in this run is taken only
 * above its floor, kept on disk and raised before the packet is used; a fresh run nudges the sender of a stale one.
 * A new peer incarnation (its boot epoch, carried in every instruction) ends this side's channels and takes it a
 * new epoch, since the new peer's floor may cover the old one. Restarts, replays of any packet ever sent, drops and
 * application swaps are the environment's; the core holds the link, so a swap leaves it alone.
 * The store is a file (FileEpochStore::open): the environment may delete it, or put another key's file in its place,
 * and a new run opens it. A missing file is a new store only under a key made just now (key_is_new: the server's
 * load_or_create_link_key made it; the client has no link-client.adopted record of it, app/engine's
 * open_client_epoch_store); otherwise, and for another key's file, the open is refused and the side does not run.
 * A run that saves (a new epoch, a raised floor) writes the whole file again. The environment never removes both the
 * client's record and its epoch file (moving its state directory aside) except with StaleCopy, which stands also for a
 * second window given the same key: a client state of its own, new, so its epochs start again at 1 under the used key.
 * Each run's cipher draws a salt that is the nonce's first four bytes (link.h); the model takes each run's salt to be
 * its own (two runs draw the same with odds 2^-32), so a nonce is <<side, run, seq>>: what a store fault or a second
 * window mints again is still never the same nonce.
 *
 * Mode "ok" is the code. Each other mode is one old bug, reproduced by a reversed witness (core/models/witnesses):
 *   noepoch    no epoch kept: every run starts its sequence at 0 and counts on    NoNonceReuse          WLinkEpochNoEpoch
 *   wrapepoch  the epoch is a clock that wraps (the 22-bit millisecond layout)     NoNonceReuse          WLinkEpochWrap
 *   old        the code before: no epoch, the window first, a fresh run takes all  RestartNeverSilenced  WLinkEpochOldOrder
 *   nofloor    a fresh run takes any packet                                        NoReplayAcrossRestart WLinkEpochNoFloor
 *   nonudge    a fresh run drops a live peer's packets and says nothing            ReconnectAfterRestart WLinkEpochNoNudge
 *   appowned   the application process owns the link: a swap restarts it          ConnectionSurvivesSwap WLinkEpochAppOwned
 *   oldopen    the open before a2a74d3c: a missing file or another key's starts    NoNonceTwice          WLinkEpochOldOpen
 *              the epochs again at 1 under the used key
 *   noadopted  the client before 19311e1f: no adoption record, its key always      NoNonceTwice          WLinkEpochNoAdopted
 *              new, so its missing file is a new store
 *   nosalt     the nonce before the per-run salt: <<side, seq>> alone, so a        NoNonceTwice          WLinkEpochStale
 *              restored epoch file or a second window seals a nonce again
 *)
EXTENDS Integers, FiniteSets, CoreLinkLayout

CONSTANTS
    EBits,        \* epoch bits: the store's epochs are 1..2^EBits - 1, then the key is used up
    MaxRestarts,  \* restarts of each side
    MaxReplays,   \* replays of a packet ever sent, by anyone on the path
    MaxDrops,     \* packets the path loses
    MaxSwaps,     \* application swaps
    MaxExtra,     \* sends no rule needed (a heartbeat at any moment), over the whole run
    MaxLosses,    \* store faults: an epoch file deleted or replaced by another key's, the client's record deleted
    StaleCopy,    \* a store fault may also put back an older copy of the side's own file (a restored backup)
    NetCap,       \* packets in flight at once
    Window,       \* the replay window's width (64 in the code)
    Mode

ASSUME CBits >= 1 /\ EBits >= 1 /\ NetCap >= 1 /\ Window >= 1

Peers == {"c", "s"}
Other(p) == IF p = "c" THEN "s" ELSE "c"
MaxEpoch == 2^EBits - 1
SeqLimit == 2^(EBits + CBits)
Max(a, b) == IF a > b THEN a ELSE b
QuietMax == 2  \* see Needed
OldCode == Mode = "old"
KeepsNoEpoch == Mode \in {"noepoch", "old"}

VARIABLES
    inc, incs,          \* each side's incarnation (its boot epoch on the wire), and the last one handed out
    next, floor,        \* each side's store: its last epoch, and the highest peer epoch it ever took in
    seq,                \* each side's last sequence sent (SeqOf(epoch, 0) right after a new epoch)
    hasRx, rxHigh, rxSeen,  \* the receive state of this run: whether it took anything, its highest, its window
    peerInc,            \* the peer incarnation this run last took a packet from (0: none)
    nudge,              \* a fresh run owes the sender of a stale packet a heartbeat
    quiet,              \* packets a side sent while the other did nothing (the model's stand-in for time, Needed)
    fromInc,            \* for RestartNeverSilenced: [inc, hi] of the newest packet taken from each peer run
    net,                \* packets in flight: [src, seq, inc], unique (a run is its inc)
    maxSent, reused,    \* each side's highest sequence ever sent; a send not above it (so a nonce could repeat)
    rec, recTaken,      \* the one packet the path recorded to replay, and which sides ever took it in
    replayAcc,          \* a side took the recorded packet in twice, across any restarts
    silenced,           \* a current packet newer than all its run sent before was dropped with no nudge
    restarts, seenRestarts, swaps, replays, drops, extra, clock,
    file,               \* each side's epoch file on disk: "ok" (it holds next and floor), "missing", "foreign" (another
                        \* key's), "stale" (an older copy of its own)
    adopted,            \* the client's link-client.adopted record of the key is on disk
    down,               \* the side's last open was refused: it does not run
    sent, twice,        \* every nonce ever sealed, <<side, salt, seq>> (the key is one for good); one sealed a second time
    losses

store == <<file, adopted, down, sent, twice, losses>>
vars == <<inc, incs, next, floor, seq, hasRx, rxHigh, rxSeen, peerInc, nudge, quiet, fromInc, net, maxSent, reused, rec, recTaken,
          replayAcc, silenced, restarts, seenRestarts, swaps, replays, drops, extra, clock, store>>

\* A new epoch for p (the code's Session::mint_epoch): from the store, or as each old bug made it.
MintFrom(p, n) ==
    CASE KeepsNoEpoch -> [ok |-> TRUE, seq |-> seq[p], next |-> n]
      [] Mode = "wrapepoch" -> [ok |-> TRUE, seq |-> SeqOf(clock, 0), next |-> n]
      [] OTHER -> IF n < MaxEpoch
                  THEN [ok |-> TRUE, seq |-> SeqOf(n + 1, 0), next |-> n + 1]
                  ELSE [ok |-> FALSE, seq |-> seq[p], next |-> n]
Mint(p) == MintFrom(p, next[p])
\* The salt of p's current run (Aes256OcbCipher::create): its own in the code; none before it (every old mode).
Salt(p) == IF Mode = "ok" THEN inc[p] ELSE 0

UsesStore == ~KeepsNoEpoch /\ Mode # "wrapepoch"
\* The nonces sealed are kept only where a store fault can occur: with none, every send is above all before
\* (NoNonceReuse), which implies NoNonceTwice, and the set would only multiply the states.
Faults == MaxLosses > 0
\* key_is_new at an open after the first (Init's): the server's key was made at its first start; the client's is new
\* while it has no record of adopting it (before 19311e1f it passed true on every start).
KeyIsNew(p) == p = "c" /\ (Mode = "noadopted" \/ ~adopted)
\* FileEpochStore::open: the store a new run of p starts with, or refused.
Opened(p) ==
    CASE ~UsesStore \/ file[p] = "ok" -> [ok |-> TRUE, next |-> next[p], floor |-> floor[p]]
      [] file[p] = "stale" -> [ok |-> TRUE, next |-> 1, floor |-> 0]  \* its check is this key's: nothing can tell
      [] Mode = "oldopen" \/ (file[p] = "missing" /\ KeyIsNew(p)) -> [ok |-> TRUE, next |-> 0, floor |-> 0]
      [] OTHER -> [ok |-> FALSE, next |-> next[p], floor |-> floor[p]]
\* A save writes the whole file (FileEpochStore::save): a run that changed its store puts it back.
Saved(p, changed) == IF UsesStore /\ changed THEN [file EXCEPT ![p] = "ok"] ELSE file

\* The sequence of p's next packet (Session::transmit): the counter on, or a new epoch when it is used up.
NextSeq(p) ==
    IF KeepsNoEpoch
    THEN [ok |-> seq[p] + 1 < SeqLimit, seq |-> seq[p] + 1, next |-> next[p]]
    ELSE IF CtrOf(seq[p]) = MaxCtr
         THEN LET m == Mint(p) IN [ok |-> m.ok, seq |-> m.seq + 1, next |-> m.next]
         ELSE [ok |-> TRUE, seq |-> seq[p] + 1, next |-> next[p]]

\* Each side has taken a packet of the other's current run in this run of its own.
BothLinked == \A p \in Peers : hasRx[p] /\ peerInc[p] = inc[Other(p)]

TypeOK ==
    /\ \A p \in Peers : next[p] \in 0..MaxEpoch /\ floor[p] \in 0..MaxEpoch /\ seq[p] \in 0..SeqLimit
    /\ reused \in BOOLEAN /\ replayAcc \in BOOLEAN /\ silenced \in BOOLEAN
    /\ file \in [Peers -> {"ok", "missing", "foreign", "stale"}] /\ adopted \in BOOLEAN /\ down \in [Peers -> BOOLEAN]
    /\ sent \subseteq Peers \X Nat \X (0..SeqLimit) /\ twice \in BOOLEAN /\ losses \in 0..MaxLosses

Init ==
    /\ inc = [c |-> 1, s |-> 2] /\ incs = 2
    /\ next = [p \in Peers |-> IF Mode \in {"noepoch", "old", "wrapepoch"} THEN 0 ELSE 1]
    /\ seq = [p \in Peers |-> IF Mode \in {"noepoch", "old", "wrapepoch"} THEN 0 ELSE SeqOf(1, 0)]
    /\ floor = [p \in Peers |-> 0]
    /\ hasRx = [p \in Peers |-> FALSE] /\ rxHigh = [p \in Peers |-> 0] /\ rxSeen = [p \in Peers |-> {}]
    /\ peerInc = [p \in Peers |-> 0] /\ nudge = [p \in Peers |-> FALSE] /\ quiet = [p \in Peers |-> 0]
    /\ fromInc = [p \in Peers |-> [inc |-> 0, hi |-> 0]]
    /\ net = {} /\ maxSent = [p \in Peers |-> -1] /\ reused = FALSE
    /\ rec = [src |-> "none", seq |-> 0, inc |-> 0] /\ recTaken = [p \in Peers |-> FALSE]
    /\ replayAcc = FALSE /\ silenced = FALSE
    /\ restarts = [p \in Peers |-> 0] /\ seenRestarts = [p \in Peers |-> 0]
    /\ swaps = 0 /\ replays = 0 /\ drops = 0 /\ extra = 0 /\ clock = 0
    /\ file = [p \in Peers |-> "ok"] /\ adopted = TRUE /\ down = [p \in Peers |-> FALSE]
    /\ sent = {} /\ twice = FALSE /\ losses = 0

\* The server speaks only to a peer it took a packet from, or to the sender of a stale packet it nudges.
CanSend(p) == ~down[p] /\ (p = "c" \/ hasRx[p] \/ nudge[p])

Send(p) ==
    /\ CanSend(p) /\ Cardinality(net) < NetCap
    /\ LET n == NextSeq(p)
           pkt == [src |-> p, seq |-> n.seq, inc |-> inc[p]]
       IN /\ n.ok
          /\ net' = net \cup {pkt}
          /\ seq' = [seq EXCEPT ![p] = n.seq] /\ next' = [next EXCEPT ![p] = n.next]
          /\ maxSent' = [maxSent EXCEPT ![p] = Max(maxSent[p], n.seq)]
          /\ reused' = (reused \/ n.seq <= maxSent[p])
          /\ twice' = (twice \/ IF Faults THEN <<p, Salt(p), n.seq>> \in sent ELSE n.seq <= maxSent[p])
          /\ sent' = IF Faults THEN sent \cup {<<p, Salt(p), n.seq>>} ELSE sent
          /\ file' = Saved(p, n.next # next[p])
    /\ nudge' = [nudge EXCEPT ![p] = FALSE]
    /\ quiet' = [quiet EXCEPT ![p] = IF quiet[p] < QuietMax THEN quiet[p] + 1 ELSE quiet[p], ![Other(p)] = 0]
    /\ UNCHANGED <<inc, incs, floor, hasRx, rxHigh, rxSeen, peerInc, fromInc, rec, recTaken, replayAcc, silenced,
                   restarts, seenRestarts, swaps, replays, drops, clock, adopted, down, losses>>

\* Heartbeats and retransmissions: the code sends them on timers; the model sends while either side is not linked
\* to the other's current run (Needed, under fairness) or at any moment a bounded number of times (Extra).
\* A side has one needed packet in flight at a time (its timers pace it); an extra one may overtake it. And it sends
\* at most QuietMax needed packets while the other side does nothing (sends, takes a packet in, or restarts): in the
\* code the epochs outlast any run (2^22 of them, each of 2^40 packets), while at the model's width a side scheduled
\* alone would use them all up before the other side's turn. A side whose peer stays silent for ever stops: that is
\* the wedge ReconnectAfterRestart rules out.
InFlight(p) == \E pkt \in net : pkt.src = p
Needed(p) == (nudge[p] \/ ~BothLinked) /\ ~InFlight(p) /\ (nudge[p] \/ quiet[p] < QuietMax) /\ Send(p) /\ UNCHANGED extra
Extra(p) == extra < MaxExtra /\ Send(p) /\ extra' = extra + 1

Deliver(pkt) ==
    LET p == Other(pkt.src)
        e == EpochOf(pkt.seq)
        newE == ~hasRx[p] \/ e # EpochOf(rxHigh[p])
        stale == CASE OldCode -> FALSE
                   [] Mode = "nofloor" -> hasRx[p] /\ newE /\ e < EpochOf(rxHigh[p])
                   [] OTHER -> newE /\ e <= floor[p]
        windowed == IF OldCode THEN hasRx[p] ELSE ~newE
        dup == windowed /\ pkt.seq <= rxHigh[p] /\ (pkt.seq \in rxSeen[p] \/ rxHigh[p] - pkt.seq >= Window)
        take == ~stale /\ ~dup
        doNudge == stale /\ ~hasRx[p] /\ Mode # "nonudge"
        current == pkt.inc = inc[pkt.src] /\ (pkt.inc # fromInc[p].inc \/ pkt.seq > fromInc[p].hi)
        restarted == take /\ peerInc[p] # 0 /\ pkt.inc # peerInc[p]
        m == Mint(p)
    IN
    /\ pkt \in net /\ ~down[p]
    /\ net' = net \ {pkt}
    /\ silenced' = (silenced \/ (current /\ ~take /\ ~doNudge))
    /\ IF take
       THEN /\ floor' = IF ~OldCode /\ newE THEN [floor EXCEPT ![p] = Max(floor[p], e)] ELSE floor
            /\ hasRx' = [hasRx EXCEPT ![p] = TRUE]
            /\ rxHigh' = [rxHigh EXCEPT ![p] = IF ~OldCode /\ newE THEN pkt.seq ELSE Max(rxHigh[p], pkt.seq)]
            /\ rxSeen' = [rxSeen EXCEPT ![p] = IF ~OldCode /\ newE THEN {pkt.seq} ELSE rxSeen[p] \cup {pkt.seq}]
            /\ recTaken' = IF pkt = rec THEN [recTaken EXCEPT ![p] = TRUE] ELSE recTaken
            /\ replayAcc' = (replayAcc \/ (pkt = rec /\ recTaken[p]))
            /\ peerInc' = [peerInc EXCEPT ![p] = pkt.inc]
            /\ quiet' = [quiet EXCEPT ![p] = 0]
            /\ fromInc' = [fromInc EXCEPT ![p] = IF pkt.inc = fromInc[p].inc THEN [inc |-> pkt.inc, hi |-> Max(fromInc[p].hi, pkt.seq)]
                                                                              ELSE [inc |-> pkt.inc, hi |-> pkt.seq]]
            /\ seenRestarts' = IF restarted THEN [seenRestarts EXCEPT ![p] = seenRestarts[p] + 1] ELSE seenRestarts
            /\ IF restarted /\ m.ok
               THEN seq' = [seq EXCEPT ![p] = m.seq] /\ next' = [next EXCEPT ![p] = m.next]
               ELSE UNCHANGED <<seq, next>>
            /\ file' = Saved(p, floor'[p] # floor[p] \/ next'[p] # next[p])
            /\ UNCHANGED nudge
       ELSE /\ nudge' = IF doNudge THEN [nudge EXCEPT ![p] = TRUE] ELSE nudge
            /\ UNCHANGED <<floor, hasRx, rxHigh, rxSeen, recTaken, replayAcc, peerInc, quiet, fromInc, seenRestarts, seq, next, file>>
    /\ UNCHANGED <<inc, incs, maxSent, reused, rec, restarts, swaps, replays, drops, extra, clock, adopted, down, sent, twice, losses>>

\* A new run of p: its receive state is gone; its store is what the open of its file gives, or the open is refused and
\* the run is down. A client opening with no record writes its epoch file, then the record (a crash between them
\* leaves the state LoseAdopted makes).
NewRun(p) ==
    LET o == Opened(p)
        m == MintFrom(p, o.next) IN
    /\ inc' = [inc EXCEPT ![p] = incs + 1] /\ incs' = incs + 1
    /\ hasRx' = [hasRx EXCEPT ![p] = FALSE] /\ rxHigh' = [rxHigh EXCEPT ![p] = 0] /\ rxSeen' = [rxSeen EXCEPT ![p] = {}]
    /\ peerInc' = [peerInc EXCEPT ![p] = 0] /\ nudge' = [nudge EXCEPT ![p] = FALSE] /\ quiet' = [q \in Peers |-> 0]
    /\ down' = [down EXCEPT ![p] = ~o.ok]
    /\ floor' = [floor EXCEPT ![p] = o.floor]
    /\ file' = Saved(p, o.ok)
    /\ adopted' = (adopted \/ (p = "c" /\ o.ok /\ Mode # "noadopted"))
    /\ IF KeepsNoEpoch
       THEN seq' = [seq EXCEPT ![p] = 0] /\ UNCHANGED next
       ELSE IF ~o.ok THEN UNCHANGED <<seq, next>>
       ELSE IF m.ok
            THEN seq' = [seq EXCEPT ![p] = m.seq] /\ next' = [next EXCEPT ![p] = m.next]
            ELSE seq' = [seq EXCEPT ![p] = SeqOf(MaxEpoch, MaxCtr)] /\ next' = [next EXCEPT ![p] = o.next]

Restart(p) ==
    /\ restarts[p] < MaxRestarts
    /\ NewRun(p)
    /\ restarts' = [restarts EXCEPT ![p] = restarts[p] + 1]
    /\ UNCHANGED <<fromInc, net, maxSent, reused, rec, recTaken, replayAcc, silenced, seenRestarts, swaps, replays,
                   drops, extra, clock, sent, twice, losses>>

\* An application swap or crash. Core holds the link, so it is not touched; in "appowned" the link lived in the
\* application process, so the server's link is a new run.
AppSwap ==
    /\ swaps < MaxSwaps
    /\ swaps' = swaps + 1
    /\ IF Mode = "appowned"
       THEN NewRun("s")
       ELSE UNCHANGED <<inc, incs, hasRx, rxHigh, rxSeen, peerInc, nudge, quiet, seq, next, floor, file, adopted, down>>
    /\ UNCHANGED <<fromInc, net, maxSent, reused, rec, recTaken, replayAcc, silenced, restarts, seenRestarts,
                   replays, drops, extra, clock, sent, twice, losses>>

\* The path records one packet it sees, once, and may later send it again (any number of restarts after).
Record ==
    /\ rec.src = "none"
    /\ \E pkt \in net : rec' = pkt
    /\ UNCHANGED <<inc, incs, next, floor, seq, hasRx, rxHigh, rxSeen, peerInc, nudge, quiet, fromInc, net, maxSent, reused,
                   recTaken, replayAcc, silenced, restarts, seenRestarts, swaps, replays, drops, extra, clock, store>>

Replay ==
    /\ replays < MaxReplays /\ Cardinality(net) < NetCap
    /\ rec.src # "none" /\ rec \notin net
    /\ net' = net \cup {rec}
    /\ replays' = replays + 1
    /\ UNCHANGED <<inc, incs, next, floor, seq, hasRx, rxHigh, rxSeen, peerInc, nudge, quiet, fromInc, maxSent, reused, rec,
                   recTaken, replayAcc, silenced, restarts, seenRestarts, swaps, drops, extra, clock, store>>

Drop ==
    /\ drops < MaxDrops
    /\ \E pkt \in net : net' = net \ {pkt}
    /\ drops' = drops + 1
    /\ UNCHANGED <<inc, incs, next, floor, seq, hasRx, rxHigh, rxSeen, peerInc, nudge, quiet, fromInc, maxSent, reused, rec,
                   recTaken, replayAcc, silenced, restarts, seenRestarts, swaps, replays, extra, clock, store>>

\* The wall clock of the old layout, which wraps (2^22 ms, about 70 minutes, in the code; 2^EBits here).
Tick ==
    /\ Mode = "wrapepoch"
    /\ clock' = (clock + 1) % (MaxEpoch + 1)
    /\ UNCHANGED <<inc, incs, next, floor, seq, hasRx, rxHigh, rxSeen, peerInc, nudge, quiet, fromInc, net, maxSent, reused, rec,
                   recTaken, replayAcc, silenced, restarts, seenRestarts, swaps, replays, drops, extra, store>>

\* The environment's store faults, between runs or during one: the epoch file deleted, or replaced by another key's,
\* or (with StaleCopy) by an older copy of its own (a backup restored: the one from the side's first start, next 1,
\* floor 0), or the client's adoption record deleted; with StaleCopy also the client's record and its file together (its
\* state directory moved aside, or a second window's own new state under the same key: the header).
StoreFault ==
    /\ UsesStore /\ losses < MaxLosses
    /\ losses' = losses + 1
    /\ \/ \E p \in Peers : /\ file[p] = "ok" /\ (p = "c" => adopted)
                           /\ file' = [file EXCEPT ![p] = "missing"] /\ UNCHANGED adopted
       \/ \E p \in Peers : /\ file[p] # "foreign"
                           /\ file' = [file EXCEPT ![p] = "foreign"] /\ UNCHANGED adopted
       \/ \E p \in Peers : /\ StaleCopy /\ file[p] # "stale"
                           /\ file' = [file EXCEPT ![p] = "stale"] /\ UNCHANGED adopted
       \/ /\ adopted /\ file["c"] = "ok"
          /\ adopted' = FALSE /\ UNCHANGED file
       \/ /\ StaleCopy /\ adopted /\ file["c"] = "ok"
          /\ adopted' = FALSE /\ file' = [file EXCEPT !["c"] = "missing"]
    /\ UNCHANGED <<inc, incs, next, floor, seq, hasRx, rxHigh, rxSeen, peerInc, nudge, quiet, fromInc, net, maxSent, reused, rec,
                   recTaken, replayAcc, silenced, restarts, seenRestarts, swaps, replays, drops, extra, clock, down, sent, twice>>

Next ==
    \/ \E p \in Peers : Needed(p) \/ Extra(p) \/ Restart(p)
    \/ \E pkt \in net : Deliver(pkt)
    \/ AppSwap \/ Record \/ Replay \/ Drop \/ Tick \/ StoreFault

Spec == Init /\ [][Next]_vars

FairSpec ==
    /\ Spec
    /\ \A p \in Peers : WF_vars(Needed(p))
    /\ WF_vars(\E pkt \in net : Deliver(pkt))

\* No <<sender, sequence>> is ever sent twice under the key, by any run of the sender: OCB's nonce never repeats. Held
\* as its sufficient condition, which the code keeps: every sequence a side sends is above all it sent before.
NoNonceReuse == ~reused
\* The nonce itself: no (key, salt, epoch, counter) is sealed twice in a direction, by any run, across store faults (the
\* key is one for good, so a nonce is <<side, salt, seq>>). The open must never start a used key's epochs again, and
\* where nothing on disk can tell (a restored file, a second window) the run's salt keeps the nonce new.
NoNonceTwice == ~twice
\* No packet is ever taken in twice by a side, across any number of its restarts (the recorded one, replayed).
NoReplayAcrossRestart == ~replayAcc
\* A packet of the sender's current run, newer than all that run sent before, is taken in, or the receiver is fresh
\* and nudges its sender: a restart is never answered with silence (the old code dropped the restarted sender's
\* packets as replays, for as long as it took to count past the old run's sequence).
RestartNeverSilenced == ~silenced
\* The window sees a new server run only when the server, the core, restarted: never because of an application swap.
ConnectionSurvivesSwap == seenRestarts["c"] <= restarts["s"]

\* After the last restart, both sides come to take each other's current runs in, and stay so.
ReconnectAfterRestart == <>[]BothLinked
=============================================================================
