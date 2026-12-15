----------------------------- MODULE RepeatWakes -----------------------------
(***************************************************************************)
(* Timers: wakes that repeat (src/sync/notes.h wakeSchedule, postWake,     *)
(* nextDue, deliveryId, wakeStep, wakeDelivered, cancelWake; Hub::         *)
(* deliverNote; Drivers::serveWakes; server/note_store.h; docs/notes.md,   *)
(* "Timers"). Beside Notes.tla, which has the wake delivered once.         *)
(*                                                                         *)
(* An AI sets a timer with a key, a first time and a period: it is due at  *)
(* start + n * period. A timer posted with the key of one pending replaces *)
(* it. A pass over a due timer delivers it as a turn of its AI, never      *)
(* while a turn is open; the delivery commits its receipt, named by the    *)
(* timer and this due time, in the same step as the turn, and the timer's  *)
(* next due is the first slot of its cadence after now, so the slots it    *)
(* missed (the AI busy, the server down) are one delivery. The notes file  *)
(* is written after (Save): a crash between leaves the old due in the      *)
(* file, and the next server's pass finds that due's receipt and moves the *)
(* timer on without delivering it again. A post and a cancel are written   *)
(* before they are answered. Time is the model's clock, one tick a step;   *)
(* the server may crash at any step and start again from its files.        *)
(*                                                                         *)
(* The arithmetic is the code's: Next is nextDue.                          *)
(*                                                                         *)
(* Bug reverses one rule:                                                  *)
(*   "mid_turn"      a pass that does not wait for the turn (NoMidTurn)    *)
(*   "fires_twice"   a pass blind to the store's receipt (FiresOnce)       *)
(*   "burst"         the next due one period after the last, however far   *)
(*                   behind now (NoBurst)                                  *)
(*   "drift"         the next due one period after now, off the cadence    *)
(*                   (OnCadence)                                           *)
(*   "once"          a timer removed when delivered (Survives)             *)
(*   "id_receipt"    a receipt named by the timer alone, so one delivery's *)
(*                   receipt reads as every later one's (DoneOnlyIfDelivered) *)
(*   "stack"         a post that does not replace its key's (OnePerKey)    *)
(*   "cancel_memory" a cancel not written to the file (CancelFinal)        *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS Timers, Keys, Periods, Lead, Horizon, Bug

ASSUME Bug \in {"none", "mid_turn", "fires_twice", "burst", "drift", "once", "id_receipt", "stack", "cancel_memory"}
ASSUME Timers \subseteq 1..9 /\ \A p \in Periods : p \in Nat /\ p > 0 /\ Lead \in Nat /\ Lead > 0 /\ Horizon \in Nat

None == "none"

VARIABLES
    up,         \* the server runs
    now,        \* the clock
    turn,       \* the AI has a turn open
    key,        \* [Timers -> Keys \cup {None}]: each posted timer's key, None before it is posted
    start,      \* [Timers -> Nat]: its first due
    period,     \* [Timers -> Nat]: its period
    mem,        \* [Timers -> Nat]: its next due in the running server's notes, 0 when not pending there
    file,       \* [Timers -> Nat]: its next due in the notes file, 0 when not there
    receipts,   \* the deliveries the store holds, <<timer, due>>
    cancelled,  \* the timers cancelled
    replaced,   \* the timers replaced by a post of their key
    fired,      \* ghost: the deliveries made, <<timer, due>>
    lastAt,     \* ghost: [Timers -> -1..Horizon], when each was last delivered
    again,      \* ghost: a delivery made twice
    mid,        \* ghost: a delivery into an open turn
    burst,      \* ghost: a timer delivered twice at one time
    stale,      \* ghost: a next due set at or before now
    skipped,    \* ghost: a due passed as delivered that was not
    late        \* ghost: a timer delivered after it was cancelled

vars == <<up, now, turn, key, start, period, mem, file, receipts, cancelled, replaced, fired, lastAt, again, mid,
          burst, stale, skipped, late>>

Init ==
    /\ up = TRUE /\ now = 0 /\ turn = FALSE
    /\ key = [t \in Timers |-> None] /\ start = [t \in Timers |-> 0] /\ period = [t \in Timers |-> 0]
    /\ mem = [t \in Timers |-> 0] /\ file = [t \in Timers |-> 0]
    /\ receipts = {} /\ cancelled = {} /\ replaced = {} /\ fired = {} /\ lastAt = [t \in Timers |-> -1]
    /\ again = FALSE /\ mid = FALSE /\ burst = FALSE /\ stale = FALSE /\ skipped = FALSE /\ late = FALSE

Posted == {t \in Timers : key[t] # None}

\* nextDue: the first start + n * p strictly after at (at >= s).
Next(s, p, at) == s + ((at - s) \div p + 1) * p

\* nexus_bus_send with every and key: first due s (at or in, or one period from now), written before it is answered.
\* Timers are posted in id order, as the code numbers them.
Post(t, k, s, p) ==
    /\ up /\ key[t] = None /\ \A u \in Timers : u < t => key[u] # None
    /\ LET old == IF Bug = "stack" THEN {} ELSE {u \in Timers : mem[u] # 0 /\ key[u] = k}
           m == [u \in Timers |-> IF u = t THEN s ELSE IF u \in old THEN 0 ELSE mem[u]]
       IN /\ key' = [key EXCEPT ![t] = k] /\ start' = [start EXCEPT ![t] = s] /\ period' = [period EXCEPT ![t] = p]
          /\ mem' = m /\ file' = m /\ replaced' = replaced \cup old
    /\ UNCHANGED <<up, now, turn, receipts, cancelled, fired, lastAt, again, mid, burst, stale, skipped, late>>

\* nexus_bus_status cancel: final, written before it is answered.
Cancel(t) ==
    /\ up /\ mem[t] # 0
    /\ mem' = [mem EXCEPT ![t] = 0]
    /\ file' = IF Bug = "cancel_memory" THEN file ELSE [mem EXCEPT ![t] = 0]
    /\ cancelled' = cancelled \cup {t}
    /\ UNCHANGED <<up, now, turn, key, start, period, receipts, replaced, fired, lastAt, again, mid, burst, stale,
                   skipped, late>>

\* A turn opens (the person's prompt, another AI's message) or ends.
Turn ==
    /\ up /\ turn' = ~turn
    /\ UNCHANGED <<up, now, key, start, period, mem, file, receipts, cancelled, replaced, fired, lastAt, again, mid,
                   burst, stale, skipped, late>>

\* The clock goes on, the server up or not.
Tick ==
    /\ now < Horizon /\ now' = now + 1
    /\ UNCHANGED <<up, turn, key, start, period, mem, file, receipts, cancelled, replaced, fired, lastAt, again, mid,
                   burst, stale, skipped, late>>

\* A pass over a due timer (wakeStep): Done when the store has this due's receipt (delivered before a crash kept the
\* file from saying so): moved on, not delivered. Wait (disabled) while the turn is open. Else Deliver: the turn and the
\* receipt in one store step, and the timer moved on in memory (wakeDelivered).
Deliver(t) ==
    /\ up /\ mem[t] # 0 /\ mem[t] <= now
    /\ LET slot == mem[t]
           rid == IF Bug = "id_receipt" THEN <<t, 0>> ELSE <<t, slot>>
           done == rid \in receipts /\ Bug # "fires_twice"
           after == CASE Bug = "once" -> 0
                      [] Bug = "burst" -> slot + period[t]
                      [] Bug = "drift" -> now + period[t]
                      [] OTHER -> Next(start[t], period[t], now)
       IN /\ mem' = [mem EXCEPT ![t] = after]
          /\ stale' = (stale \/ (after # 0 /\ after <= now))
          /\ \/ /\ done
                /\ skipped' = (skipped \/ <<t, slot>> \notin fired)
                /\ UNCHANGED <<turn, receipts, fired, lastAt, again, mid, burst, late>>
             \/ /\ ~done /\ (~turn \/ Bug = "mid_turn")
                /\ receipts' = receipts \cup {rid}
                /\ fired' = fired \cup {<<t, slot>>}
                /\ again' = (again \/ <<t, slot>> \in fired)
                /\ mid' = (mid \/ turn)
                /\ burst' = (burst \/ lastAt[t] = now)
                /\ lastAt' = [lastAt EXCEPT ![t] = now]
                /\ late' = (late \/ t \in cancelled)
                /\ turn' = TRUE
                /\ UNCHANGED skipped
    /\ UNCHANGED <<up, now, key, start, period, file, cancelled, replaced>>

\* The notes are written as they are now (after a delivery).
Save ==
    /\ up /\ file # mem /\ file' = mem
    /\ UNCHANGED <<up, now, turn, key, start, period, mem, receipts, cancelled, replaced, fired, lastAt, again, mid,
                   burst, stale, skipped, late>>

Crash ==
    /\ up /\ up' = FALSE /\ mem' = [t \in Timers |-> 0] /\ turn' = FALSE
    /\ UNCHANGED <<now, key, start, period, file, receipts, cancelled, replaced, fired, lastAt, again, mid, burst,
                   stale, skipped, late>>

Restart ==
    /\ ~up /\ up' = TRUE /\ mem' = file
    /\ UNCHANGED <<now, turn, key, start, period, file, receipts, cancelled, replaced, fired, lastAt, again, mid,
                   burst, stale, skipped, late>>

NextStep ==
    \/ \E t \in Timers, k \in Keys, s \in now + 1..now + Lead, p \in Periods : Post(t, k, s, p)
    \/ \E t \in Timers : Cancel(t) \/ Deliver(t)
    \/ Turn \/ Tick \/ Save \/ Crash \/ Restart

Spec == Init /\ [][NextStep]_vars

Dues == 0..Horizon + Lead + 2 * (IF Periods = {} THEN 0 ELSE CHOOSE p \in Periods : \A q \in Periods : q <= p)

TypeOK ==
    /\ up \in BOOLEAN /\ now \in 0..Horizon /\ turn \in BOOLEAN
    /\ key \in [Timers -> Keys \cup {None}] /\ start \in [Timers -> Dues] /\ period \in [Timers -> Periods \cup {0}]
    /\ mem \in [Timers -> Dues] /\ file \in [Timers -> Dues]
    /\ receipts \subseteq Timers \X Dues /\ fired \subseteq Timers \X Dues
    /\ cancelled \subseteq Posted /\ replaced \subseteq Posted /\ lastAt \in [Timers -> -1..Horizon]
    /\ again \in BOOLEAN /\ mid \in BOOLEAN /\ burst \in BOOLEAN /\ stale \in BOOLEAN /\ skipped \in BOOLEAN
    /\ late \in BOOLEAN

\* Never into an open turn.
NoMidTurn == ~mid

\* Each due of each timer is delivered at most once, through any crash.
FiresOnce == ~again

\* The slots a timer missed are one delivery, never a burst: never two at one time.
NoBurst == ~burst

\* After a delivery, the next due is after now.
NextInFuture == ~stale

\* A timer's due, in memory and in the file, is always on its cadence.
OnCadence ==
    \A t \in Timers :
        /\ mem[t] # 0 => mem[t] >= start[t] /\ (mem[t] - start[t]) % period[t] = 0
        /\ file[t] # 0 => file[t] >= start[t] /\ (file[t] - start[t]) % period[t] = 0

\* A due is passed as delivered only when it was.
DoneOnlyIfDelivered == ~skipped

\* At most one pending timer per key, in memory and in the file: set again, a timer replaces, never stacks.
OnePerKey ==
    \A t, u \in Timers : t # u =>
        /\ (mem[t] # 0 /\ mem[u] # 0) => key[t] # key[u]
        /\ (file[t] # 0 /\ file[u] # 0) => key[t] # key[u]

\* Cancel is final: a cancelled timer is never pending again and never delivered after.
CancelFinal == ~late /\ \A t \in cancelled : mem[t] = 0 /\ file[t] = 0

\* A timer repeats until it is cancelled or replaced: no restart, swap or install, and no delivery, ends it.
Survives == up => \A t \in Posted : (t \notin cancelled /\ t \notin replaced) => mem[t] # 0

\* One pending delivery per timer: its one next due (mem is a function); and every pending one is a posted timer.
OnePending == \A t \in Timers : (mem[t] # 0 \/ file[t] # 0) => t \in Posted

=============================================================================
