------------------------------ MODULE BusHooks ------------------------------
(***************************************************************************)
(* The bridge's inbound side (app/bus/bus_hooks.h, roadmap row 6.1        *)
(* t-sp-bridge): one supervised nova-bus hook per v2 inbox, as v1's      *)
(* BusListeners (src/server/bus_listener.{h,cpp} at v1.0.80). The code   *)
(* is the supervisor, h[i] for each inbox i; the rest is its world: the   *)
(* hook processes (the walled runner's), the outside bus, the store, time.*)
(*                                                                         *)
(* The code, per inbox (h[i].phase):                                       *)
(*   waiting    started at retryAt by the tick, unless the server's mark  *)
(*              is missing (markOk): then tried again Retry later         *)
(*   running    the hook runs; "HOOK OK" claims the name (Claim): the     *)
(*              rehook runs now, unless the inbox's last delivery was    *)
(*              refused (refusals > 0): then it is held until a delivery *)
(*              is taken (v1 BusClaimGate, models/SprintHook.tla). A      *)
(*              delivery is applied and acknowledged only once committed *)
(*              (or a duplicate); the store refusing it withholds the     *)
(*              answer (refused), and the hook ends by design.            *)
(*              Its end: after a refusal, waiting RefusedWait(refusals)   *)
(*              (1, doubling, capped); after "nova-bus too old", parked;  *)
(*              any other end, waiting Retry.                             *)
(*   releasing  asked to release (release, or configure changed its      *)
(*              address); at its deadline the tick kills it (killing).   *)
(*              Its end frees the inbox: a fresh hook if still wanted,   *)
(*              else off.                                                 *)
(*   parked     until unpark.                                             *)
(*   off        not in the supervisor.                                    *)
(* The tick is one step: every due start and every due kill at once.     *)
(*                                                                         *)
(* The world: cur[i] is the hook process started last for i, alive;      *)
(* stale[i] counts older ones still alive (the code no longer knows       *)
(* them); a crash takes the engine and its hooks (their process groups)  *)
(* with it, and the new engine configures every inbox afresh.            *)
(*                                                                         *)
(* Mode "ok" is the code. The rest are reversed witnesses, each refused: *)
(*   ack_without_commit    a delivery the store refused is acknowledged  *)
(*   restart_at_once       a hook ended by a refusal starts at once      *)
(*   rehook_while_refused  the rehook runs at every claim (v1 before     *)
(*                         2026-12-03: on a hook about to end)           *)
(*   start_while_running   a refusal makes the hook waiting before it    *)
(*                         ended: a second hook starts beside it         *)
(*   release_no_kill       a hook past its release wait is forgotten,    *)
(*                         never killed: it outlives the release         *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Inboxes,
          Msgs,          \* messages on the outside bus, by number
          InboxOf,       \* [Msgs -> Inboxes]
          MaxTime,
          Retry,         \* after an end that is not a refusal (v1 2 s)
          First,         \* after the first refusal (v1 1 s), doubling
          Cap,           \* never past (v1 30 s)
          ReleaseWait,   \* then killed (v1 5 s)
          MaxCrashes,
          MaxStoreFails,
          MaxReaddress,
          MaxTooOld,
          MaxMarkFlips,
          Mode

Modes == {"ok", "ack_without_commit", "restart_at_once", "rehook_while_refused", "start_while_running",
          "release_no_kill"}
ASSUME Mode \in Modes
ASSUME First <= Cap

\* The wait after the n'th refusal in a row: First, doubled, never past Cap (OutsideBridge::retry_after's arithmetic).
RECURSIVE RefusedWait(_)
RefusedWait(n) == IF n <= 1 THEN (IF First < Cap THEN First ELSE Cap)
                  ELSE LET p == RefusedWait(n - 1) IN
                       IF p = 0 \/ p >= Cap THEN p ELSE IF p > Cap \div 2 THEN Cap ELSE 2 * p

\* The main configuration's messages all arrive on one inbox.
OneInboxOf == [m \in Msgs |-> CHOOSE i \in Inboxes : TRUE]

Phases == {"off", "waiting", "running", "releasing", "killing", "parked"}
HookRec == [phase: Phases, wanted: BOOLEAN, refused: BOOLEAN, refusals: Nat, held: BOOLEAN, retryAt: Nat,
            deadline: Nat, exitAt: Nat, lastRefused: BOOLEAN, tooOld: BOOLEAN]
Fresh(t) == [phase |-> "waiting", wanted |-> TRUE, refused |-> FALSE, refusals |-> 0, held |-> FALSE, retryAt |-> t,
             deadline |-> 0, exitAt |-> 0, lastRefused |-> FALSE, tooOld |-> FALSE]
Off == [phase |-> "off", wanted |-> FALSE, refused |-> FALSE, refusals |-> 0, held |-> FALSE, retryAt |-> 0,
        deadline |-> 0, exitAt |-> 0, lastRefused |-> FALSE, tooOld |-> FALSE]

VARIABLES
    h,           \* [Inboxes -> HookRec]: the supervisor (the code)
    cur,         \* [Inboxes -> BOOLEAN]: the hook started last for the inbox is alive
    stale,       \* [Inboxes -> Nat]: older hooks of the inbox still alive
    claimed,     \* [Inboxes -> BOOLEAN]: the hook started last said HOOK OK (once per hook)
    markOk,      \* the server's mark is in place
    published,   \* SUBSET Msgs: on the outside bus
    handling,    \* SUBSET Msgs: answered with the acknowledgement, the outside bus not yet told
    acked,       \* SUBSET Msgs: acknowledged; never delivered again
    applied,     \* SUBSET Msgs: committed to v2's bus
    now,
    released,    \* release was called
    wasted,      \* a rehook ran on a claim while the inbox refused (ghost)
    crashes, storeFails, readdresses, tooOlds, markFlips

vars == <<h, cur, stale, claimed, markOk, published, handling, acked, applied, now, released, wasted, crashes,
          storeFails, readdresses, tooOlds, markFlips>>
counters == <<crashes, storeFails, readdresses, tooOlds, markFlips>>
msgVars == <<published, handling, acked, applied>>

TypeOK ==
    /\ h \in [Inboxes -> HookRec]
    /\ cur \in [Inboxes -> BOOLEAN]
    /\ stale \in [Inboxes -> Nat]
    /\ claimed \in [Inboxes -> BOOLEAN]
    /\ markOk \in BOOLEAN
    /\ published \subseteq Msgs /\ handling \subseteq published /\ acked \subseteq published
    /\ applied \subseteq Msgs
    /\ now \in 0..MaxTime
    /\ released \in BOOLEAN /\ wasted \in BOOLEAN

Init ==
    /\ h = [i \in Inboxes |-> Fresh(0)]
    /\ cur = [i \in Inboxes |-> FALSE]
    /\ stale = [i \in Inboxes |-> 0]
    /\ claimed = [i \in Inboxes |-> FALSE]
    /\ markOk = TRUE
    /\ published = {} /\ handling = {} /\ acked = {} /\ applied = {}
    /\ now = 0
    /\ released = FALSE /\ wasted = FALSE
    /\ crashes = 0 /\ storeFails = 0 /\ readdresses = 0 /\ tooOlds = 0 /\ markFlips = 0

----------------------------------------------------------------------------
Advance ==
    /\ now < MaxTime
    /\ now' = now + 1
    /\ UNCHANGED <<h, cur, stale, claimed, markOk, released, wasted>> /\ UNCHANGED msgVars /\ UNCHANGED counters

\* BusHooks::tick: every due start, every due kill.
Due(i) == h[i].phase = "waiting" /\ h[i].wanted /\ h[i].retryAt <= now
Past(i) == h[i].phase = "releasing" /\ h[i].deadline <= now
Starts == {i \in Inboxes : Due(i) /\ markOk}
Tick ==
    /\ \E i \in Inboxes : Due(i) \/ Past(i)
    /\ h' = [i \in Inboxes |->
               IF Due(i) THEN
                   (IF markOk THEN [h[i] EXCEPT !.phase = "running", !.refused = FALSE, !.tooOld = FALSE]
                    ELSE [h[i] EXCEPT !.retryAt = now + Retry])
               ELSE IF Past(i) THEN
                   (IF Mode = "release_no_kill" THEN (IF h[i].wanted THEN Fresh(now) ELSE Off)
                    ELSE [h[i] EXCEPT !.phase = "killing"])
               ELSE h[i]]
    /\ cur' = [i \in Inboxes |-> IF i \in Starts THEN TRUE ELSE cur[i]]
    /\ stale' = [i \in Inboxes |-> IF i \in Starts /\ cur[i] THEN stale[i] + 1 ELSE stale[i]]
    /\ claimed' = [i \in Inboxes |-> IF i \in Starts THEN FALSE ELSE claimed[i]]
    /\ UNCHANGED <<markOk, now, released, wasted>> /\ UNCHANGED msgVars /\ UNCHANGED counters

\* The hook started last ends (by itself, asked to release, or killed); BusHooks::exited.
Ended(r) ==
    CASE r.phase \in {"releasing", "killing"} -> (IF r.wanted THEN Fresh(now) ELSE Off)
      [] r.phase = "running" /\ r.refused ->
            [r EXCEPT !.phase = "waiting", !.refused = FALSE, !.refusals = r.refusals + 1,
                      !.retryAt = IF Mode = "restart_at_once" THEN now ELSE now + RefusedWait(r.refusals + 1),
                      !.lastRefused = TRUE, !.exitAt = now]
      [] r.phase = "running" /\ r.tooOld -> [r EXCEPT !.phase = "parked", !.lastRefused = FALSE, !.exitAt = now]
      [] r.phase = "running" ->
            [r EXCEPT !.phase = "waiting", !.retryAt = now + Retry, !.lastRefused = FALSE, !.exitAt = now]
      [] OTHER -> r   \* not the code's hook any more: ignored
CurExit(i) ==
    /\ cur[i]
    /\ cur' = [cur EXCEPT ![i] = FALSE]
    /\ h' = [h EXCEPT ![i] = Ended(h[i])]
    /\ UNCHANGED <<stale, claimed, markOk, now, released, wasted>> /\ UNCHANGED msgVars /\ UNCHANGED counters

\* An older hook ends: the code ignores it (another generation).
StaleExit(i) ==
    /\ stale[i] > 0
    /\ stale' = [stale EXCEPT ![i] = @ - 1]
    /\ UNCHANGED <<h, cur, claimed, markOk, now, released, wasted>> /\ UNCHANGED msgVars /\ UNCHANGED counters

Live(i) == cur[i] /\ h[i].phase = "running"

\* "HOOK OK": the claim (BusClaimGate).
Claim(i) ==
    /\ Live(i)
    /\ ~claimed[i]
    /\ claimed' = [claimed EXCEPT ![i] = TRUE]
    /\ LET run == h[i].refusals = 0 \/ Mode = "rehook_while_refused" IN
       /\ h' = [h EXCEPT ![i] = IF run THEN [@ EXCEPT !.held = FALSE] ELSE [@ EXCEPT !.held = TRUE]]
       /\ wasted' = (wasted \/ (run /\ h[i].refusals > 0))
    /\ UNCHANGED <<cur, stale, markOk, now, released>> /\ UNCHANGED msgVars /\ UNCHANGED counters

\* nova-bus here does not take --nexus-server: the hook says so (and then ends).
TooOld(i) ==
    /\ Live(i)
    /\ ~h[i].tooOld
    /\ tooOlds < MaxTooOld
    /\ tooOlds' = tooOlds + 1
    /\ h' = [h EXCEPT ![i].tooOld = TRUE]
    /\ UNCHANGED <<cur, stale, claimed, markOk, now, released, wasted>> /\ UNCHANGED msgVars
    /\ UNCHANGED <<crashes, storeFails, readdresses, markFlips>>

Publish(m) ==
    /\ m \notin published
    /\ published' = published \cup {m}
    /\ UNCHANGED <<h, cur, stale, claimed, markOk, now, released, wasted>> /\ UNCHANGED <<handling, acked, applied>>
    /\ UNCHANGED counters

\* A delivery from the running hook: BusHooks::deliver through OutsideBridge::receive. Stored: committed (or found a
\* duplicate), acknowledged, the inbox's refusals reset and a held claim run. Not stored: withheld.
Took(r) == [r EXCEPT !.refused = FALSE, !.refusals = 0, !.held = FALSE]
Deliver(m) ==
    LET i == InboxOf[m] IN
    /\ m \in published \ acked
    /\ m \notin handling
    /\ Live(i)
    /\ ~h[i].refused
    /\ \/ /\ applied' = applied \cup {m}
          /\ handling' = handling \cup {m}
          /\ h' = [h EXCEPT ![i] = Took(@)]
          /\ UNCHANGED storeFails
       \/ /\ storeFails < MaxStoreFails
          /\ storeFails' = storeFails + 1
          /\ UNCHANGED applied
          /\ handling' = IF Mode = "ack_without_commit" THEN handling \cup {m} ELSE handling
          /\ h' = [h EXCEPT ![i] =
                     IF Mode = "start_while_running"
                     THEN [@ EXCEPT !.phase = "waiting", !.refusals = h[i].refusals + 1,
                                    !.retryAt = now + RefusedWait(h[i].refusals + 1), !.lastRefused = TRUE,
                                    !.exitAt = now]
                     ELSE [@ EXCEPT !.refused = TRUE]]
    /\ UNCHANGED <<cur, stale, claimed, markOk, now, released, wasted, published, acked>>
    /\ UNCHANGED <<crashes, readdresses, tooOlds, markFlips>>

\* The helper had the acknowledgement: the outside bus never delivers it again.
AckIn(m) ==
    /\ m \in handling
    /\ handling' = handling \ {m}
    /\ acked' = acked \cup {m}
    /\ UNCHANGED <<h, cur, stale, claimed, markOk, now, released, wasted, published, applied>> /\ UNCHANGED counters

\* What a parked hook waits for changed.
Unpark(i) ==
    /\ h[i].phase = "parked"
    /\ h' = [h EXCEPT ![i] = [@ EXCEPT !.phase = "waiting", !.retryAt = now]]
    /\ UNCHANGED <<cur, stale, claimed, markOk, now, released, wasted>> /\ UNCHANGED msgVars /\ UNCHANGED counters

\* configure gives the inbox a new address: a running hook is asked to release; a waiting or parked one is fresh.
Readdress(i) ==
    /\ ~released
    /\ readdresses < MaxReaddress
    /\ h[i].phase \in {"running", "waiting", "parked"}
    /\ readdresses' = readdresses + 1
    /\ h' = [h EXCEPT ![i] = IF @.phase = "running" THEN [@ EXCEPT !.phase = "releasing", !.deadline = now + ReleaseWait]
                             ELSE Fresh(now)]
    /\ UNCHANGED <<cur, stale, claimed, markOk, now, released, wasted>> /\ UNCHANGED msgVars
    /\ UNCHANGED <<crashes, storeFails, tooOlds, markFlips>>

\* release: every hook asked to release its inbox; a waiting or parked one is dropped.
Release ==
    /\ ~released
    /\ released' = TRUE
    /\ h' = [i \in Inboxes |->
               CASE h[i].phase = "running" ->
                        [h[i] EXCEPT !.phase = "releasing", !.deadline = now + ReleaseWait, !.wanted = FALSE]
                 [] h[i].phase \in {"releasing", "killing"} -> [h[i] EXCEPT !.wanted = FALSE]
                 [] OTHER -> Off]
    /\ UNCHANGED <<cur, stale, claimed, markOk, now, wasted>> /\ UNCHANGED msgVars /\ UNCHANGED counters

MarkFlip ==
    /\ markFlips < MaxMarkFlips
    /\ markFlips' = markFlips + 1
    /\ markOk' = ~markOk
    /\ UNCHANGED <<h, cur, stale, claimed, now, released, wasted>> /\ UNCHANGED msgVars
    /\ UNCHANGED <<crashes, storeFails, readdresses, tooOlds>>

\* The engine crashes and starts again: its hooks go with it; the new engine configures every inbox afresh.
Crash ==
    /\ ~released
    /\ crashes < MaxCrashes
    /\ crashes' = crashes + 1
    /\ h' = [i \in Inboxes |-> Fresh(now)]
    /\ cur' = [i \in Inboxes |-> FALSE]
    /\ stale' = [i \in Inboxes |-> 0]
    /\ claimed' = [i \in Inboxes |-> FALSE]
    /\ handling' = {}
    /\ UNCHANGED <<markOk, now, released, wasted, published, acked, applied>>
    /\ UNCHANGED <<storeFails, readdresses, tooOlds, markFlips>>

Next ==
    \/ Advance \/ Tick \/ Release \/ MarkFlip \/ Crash
    \/ \E i \in Inboxes : CurExit(i) \/ StaleExit(i) \/ Claim(i) \/ TooOld(i) \/ Unpark(i) \/ Readdress(i)
    \/ \E m \in Msgs : Publish(m) \/ Deliver(m) \/ AckIn(m)

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------
\* Acknowledged only once committed: an acknowledged message is on v2's bus.
InNothingLost == acked \subseteq applied

\* One hook per inbox: none is started while an older one of the inbox still runs.
OneHookPerInbox == \A i \in Inboxes : stale[i] = 0

\* The code knows every hook it runs: the one started last, alive, is running, releasing or being killed.
KnowsItsHook == \A i \in Inboxes : cur[i] => h[i].phase \in {"running", "releasing", "killing"}

\* A hook ended by a refusal waits its backoff.
BackoffKept == \A i \in Inboxes :
    (h[i].phase = "waiting" /\ h[i].lastRefused) => h[i].retryAt >= h[i].exitAt + RefusedWait(h[i].refusals)

\* The rehook never runs on a hook that is about to end.
RehookOnlyOnLiveHook == ~wasted

\* Once released, no hook outlives it.
NoHookOutlives == (released /\ \A i \in Inboxes : h[i].phase = "off") =>
                  \A i \in Inboxes : ~cur[i] /\ stale[i] = 0
=============================================================================
