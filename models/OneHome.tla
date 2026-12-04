------------------------------ MODULE OneHome ------------------------------
\* One home (docs/one-home.md): what an AI's driver is started with, as the AI moves into its home and lets go of the
\* places it lived before. The AI's memory is one directory, the same on every account and across every restart of its
\* harness. Its old homes ("old_homes" in ais.json, less those it said it is done with in its home's .old-homes-done)
\* are read, never written, by a limited driver, given at each start as --read-dir; what the server last decided they
\* are is `seen` (Drivers::readsOf, Supervisor::setReads).
\*
\* The code: Supervisor (src/server/supervisor.cpp setReads, weaker, retire, the start's argv) with the command
\* Drivers::resolve gives (home.h addMemoryDir, aiMemoryDir), walked by tests/model/one_home_walk.cpp and checked by
\* OneHomeTrace.tla.
\*
\* NeverWider: a running driver reads no old home the server no longer grants (a sandbox never opens wider than the
\* configured directories). MemorySame: a running driver's memory is the AI's one directory, whatever the account.
\* TurnEndsOnlyAtFinish: a grant taken away mid-turn never ends the turn; the turn goes on under the narrower grant.
\* Faults, for the reversed witnesses: "keep_read" (a grant taken away leaves the running driver as it is),
\* "memory_per_account" (each account's memory its own, as before PR #558) and "stop_ends" (a grant taken away ends
\* the turn and leaves it ended, as before the server's stop was resumed).
EXTENDS FiniteSets

CONSTANTS Accounts, Dirs, Fault,
          Memory        \* the AI's one memory directory (home.h aiMemoryDir), whatever the account

VARIABLES account,      \* the session's account
          configured,   \* ais.json's old homes
          done,         \* the old homes the AI said it is done with (its home's .old-homes-done)
          seen,         \* the grant the server last decided: configured \ done, at the last sync
          running,      \* a driver runs
          working,      \* a turn is open
          held,         \* the old homes the running driver was started reading (--read-dir)
          mem,          \* the memory directory the running driver was started with (--memory-dir)
          dacct         \* the account the running driver was started for
vars == <<account, configured, done, seen, running, working, held, mem, dacct>>

\* The memory a driver started on account a is given; under the fault, one per account.
Mem(a) == IF Fault = "memory_per_account" THEN a ELSE Memory

TypeOK == /\ account \in Accounts
          /\ configured \subseteq Dirs /\ done \subseteq Dirs /\ seen \subseteq Dirs /\ held \subseteq Dirs
          /\ running \in BOOLEAN /\ working \in BOOLEAN
          /\ working => running

Init == /\ account \in Accounts
        /\ configured = Dirs
        /\ done = {}
        /\ seen = Dirs
        /\ running = FALSE /\ working = FALSE
        /\ held = {} /\ mem = Memory
        /\ dacct = account

\* A prompt: a driver starts if none runs, reading what the server grants now, with the AI's memory; the turn opens.
Prompt == /\ ~working
          /\ working' = TRUE /\ running' = TRUE
          /\ IF running THEN UNCHANGED <<held, mem, dacct>>
             ELSE /\ held' = seen /\ mem' = Mem(account) /\ dacct' = account
          /\ UNCHANGED <<account, configured, done, seen>>

\* The turn ends; a driver started for another account or another grant ends with it (Supervisor::retire).
Finish == /\ working
          /\ working' = FALSE
          /\ running' = (held = seen /\ dacct = account)
          /\ UNCHANGED <<account, configured, done, seen, held, mem, dacct>>

\* The session moves to another account: a running turn keeps its driver to its end; an idle driver ends now.
Switch(a) == /\ a # account
             /\ account' = a
             /\ running' = (running /\ working)
             /\ UNCHANGED <<configured, done, seen, working, held, mem, dacct>>

\* The harness ends between turns (a restart, a crash, a swap).
Restart == /\ running /\ ~working
           /\ running' = FALSE
           /\ UNCHANGED <<account, configured, done, seen, working, held, mem, dacct>>

\* The server decides the grant again from the files as they are (a reload, a session's change): a driver holding one
\* no longer granted is stopped now, its turn with it (a tightening), and the turn goes on at once in a driver started
\* with the grant as it is now, its first turn the server's prompt to go on (Supervisor::stopWeaker; the server's stop
\* is resumed, models/ResumeInterrupted.tla ServerStopResumed); one granted less or more and idle is ended; one
\* granted more and working ends at its turn's end (Finish).
SyncWith(c, d) ==
    LET s == c \ d IN
    /\ configured' = c /\ done' = d /\ seen' = s
    /\ IF running /\ ~(held \subseteq s) /\ Fault # "keep_read"
       THEN IF working /\ Fault # "stop_ends"
            THEN /\ running' = TRUE /\ working' = TRUE
                 /\ held' = s /\ mem' = Mem(account) /\ dacct' = account
            ELSE running' = FALSE /\ working' = FALSE /\ UNCHANGED <<held, mem, dacct>>
       ELSE IF running /\ ~working /\ held # s /\ Fault # "keep_read"
       THEN running' = FALSE /\ UNCHANGED <<working, held, mem, dacct>>
       ELSE UNCHANGED <<running, working, held, mem, dacct>>
    /\ UNCHANGED account

\* The person takes an old home away (nexus-server home moved), or gives one, and reloads.
Drop(o) == o \in configured /\ SyncWith(configured \ {o}, done)
Add(o) == o \notin configured /\ SyncWith(configured \cup {o}, done)
\* The AI says it has moved out of one (its home's .old-homes-done): the server takes it at its next sync.
Moved(o) == /\ o \in configured /\ o \notin done
            /\ done' = done \cup {o}
            /\ UNCHANGED <<account, configured, seen, running, working, held, mem, dacct>>
Sync == SyncWith(configured, done)

Next == \/ Prompt \/ Finish \/ Restart \/ Sync
        \/ \E a \in Accounts : Switch(a)
        \/ \E o \in Dirs : Drop(o) \/ Add(o) \/ Moved(o)

Spec == Init /\ [][Next]_vars

\* A running driver reads no old home the server does not grant now.
NeverWider == running => held \subseteq seen
\* What the server grants is only ever what ais.json names.
SeenConfigured == seen \subseteq configured
\* A running driver's memory is the AI's one directory, whatever account it runs on and however often it restarted.
MemorySame == running => mem = Memory
\* A turn ends only at its own end (Finish leaves the grant as it is): a sync that takes a grant away goes on with it.
TurnEndsOnlyAtFinish == [][working /\ ~working' => UNCHANGED <<configured, done, seen>>]_vars
=============================================================================
