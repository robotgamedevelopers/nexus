-------------------------- MODULE AppAiReadiness ----------------------------
\* Whether each AI can run, as nexus-server shows it: the book of the health check's verdicts
\* (app/sync/ai_readiness.h), bound to the code by AppAiReadinessTrace.tla over app/sync/tests/ai_readiness_walk.cpp.
\*
\* An AI is unknown until its first check, checking while a check it must wait for runs, then ready, not ready with a
\* reason, or unknown again (a driver too old to be checked). What a check looks at is `facts`: the problems that would
\* stop the AI now ({} : none). A change the server can see (the AI's entry, its account, the drivers file, a sign-in)
\* is Change: it moves the AI's generation on and shows checking at once. A change it cannot see (a macOS privacy grant
\* given or taken back, a volume mounted) is Drift, caught by the rechecks (Tick). A check sees the facts at its Start;
\* its verdict is taken at Finish only when no change came in between (its generation is still the AI's).
\*
\* The person's rules this checks:
\*   ReadyTruthful   an AI never shows ready while something stops it, but for a change no one could see since its
\*                   check began (the reversed witnesses: a stale verdict taken, a change not shown as checking)
\*   NotReadyTruthful a not-ready AI's reason is a problem it has (the same exception)
\*   DefaultsWork    an AI added with every default is ready on a normal Mac (witness: a default that is not)
\*   Settles, DriftCaught  every check ends in a verdict, and a change no one saw is caught by a recheck
\*   ContactsOnEvents a check reaches the provider (Muse: a real session) only once per event that could change its
\*                   answer: the AI added, a change the server sees (a sign-in or sign-out, the drivers file, its
\*                   entry, a server start, check-ais), the person's prompt to an AI shown not ready, or a change no
\*                   one saw that a recheck found; never on the clock (the owner, 2026-11-30: "I'd like to use use
\*                   the account ethically, without attempting to circumvent any limits or try to put any additional
\*                   load onto anthropic's services."; witness: a recheck that reaches the provider)
\*
\* The provider's step (Provider: the problems only a check that reaches the provider finds) is last before "old" in
\* Order, and a check stops at the first problem, so a check reaches it only when nothing local stops the AI. A
\* deep check (deepWanted) may reach it: one wanted by an event, or a recheck while the last deep check did not get
\* that far (reached), which then stops at the local problem unless that is gone. Any other recheck is shallow: it
\* looks at the local problems only, and the provider's answer the last deep check gave (seen) stands. Provider
\* problems change only by a change the server sees: one the provider makes alone is met by the next turn.
EXTENDS Naturals, FiniteSets, Sequences

CONSTANTS AIs,          \* the AIs that may be held
          Order,        \* what can stop an AI ("home", "account", "limit", ...), in the order a check finds them; "old"
                        \* (a driver too old to check), when there, is last
          DefaultFacts, \* the problems of an AI added with every default: none, on a normal Mac
          MaxSerial,    \* the most generations handed out (adds and changes): bounds the state space
          MaxDrift,     \* the most changes the server cannot see
          Fault,        \* "none", or a reversed witness: "stale", "silent", "norecheck", "timed"
          Provider,     \* the problems only a check that reaches the provider finds ({} : none)
          MaxPrompts    \* the most prompts to an AI shown not ready

Problems == {Order[i] : i \in 1..Len(Order)}
None == "none"
States == {"unknown", "checking", "ready", "notready"}

VARIABLES present,      \* the AI is held (in ais.json)
          shown,        \* what the windows show
          judged,       \* a verdict was taken since it was added
          gen,          \* its generation
          serial,       \* the book's last generation handed out
          running,      \* a check of it runs
          runGen,       \* with running: the generation it started at
          wanted,       \* a check should start
          reason,       \* with notready (or unknown with a verdict): the problem named
          facts,        \* the environment: what stops it now
          snap,         \* with running: the facts its check saw
          drift,        \* a change no one could see since the shown verdict's check began
          runDrift,     \* with running: a change no one could see since this check began
          untouched,    \* added with every default, and nothing changed since
          drifts,       \* changes no one could see, so far
          deepWanted,   \* the check wanted may reach the provider
          runDeep,      \* with running: the check may reach the provider
          reached,      \* the last deep check taken got as far as the provider's step
          seen,         \* the provider problems it found
          events,       \* the events that may change the answer, so far (a ghost for ContactsOnEvents)
          contacts,     \* the checks that reached the provider, so far (a ghost)
          prompts       \* the prompts to an AI shown not ready, so far

vars == <<present, shown, judged, gen, serial, running, runGen, wanted, reason, facts, snap, drift, runDrift,
          untouched, drifts, deepWanted, runDeep, reached, seen, events, contacts, prompts>>

\* What a check finds from the facts it saw: ready with none, unknown when only a too-old driver stands in the way,
\* else not ready; and the problem it names (any but "old" when there is one).
Found(f) == IF f = {} THEN "ready" ELSE IF f = {"old"} THEN "unknown" ELSE "notready"
Named(f) == IF f = {} THEN None
            ELSE Order[CHOOSE i \in 1..Len(Order) : Order[i] \in f /\ \A j \in 1..(i - 1) : Order[j] \notin f]

\* Nothing local stops it: a check that may reach the provider does.
Reaches(f) == f = {} \/ Named(f) \in Provider

\* The ghosts count, and a check is deep, only where a check can reach the provider: an instance with no Provider keeps
\* the states it had.
Bump(n) == IF Provider = {} THEN n ELSE n + 1
Deep == Provider # {}

TypeOK ==
    /\ present \in [AIs -> BOOLEAN]
    /\ shown \in [AIs -> States]
    /\ judged \in [AIs -> BOOLEAN]
    /\ gen \in [AIs -> 0..MaxSerial]
    /\ serial \in 0..MaxSerial
    /\ running \in [AIs -> BOOLEAN]
    /\ runGen \in [AIs -> 0..MaxSerial]
    /\ wanted \in [AIs -> BOOLEAN]
    /\ reason \in [AIs -> Problems \cup {None}]
    /\ facts \in [AIs -> SUBSET Problems]
    /\ snap \in [AIs -> SUBSET Problems]
    /\ drift \in [AIs -> BOOLEAN]
    /\ runDrift \in [AIs -> BOOLEAN]
    /\ untouched \in [AIs -> BOOLEAN]
    /\ drifts \in 0..MaxDrift
    /\ deepWanted \in [AIs -> BOOLEAN]
    /\ runDeep \in [AIs -> BOOLEAN]
    /\ reached \in [AIs -> BOOLEAN]
    /\ seen \in [AIs -> SUBSET Provider]
    /\ events \in [AIs -> Nat]
    /\ contacts \in [AIs -> Nat]
    /\ prompts \in 0..MaxPrompts

Init ==
    /\ present = [a \in AIs |-> FALSE]
    /\ shown = [a \in AIs |-> "unknown"]
    /\ judged = [a \in AIs |-> FALSE]
    /\ gen = [a \in AIs |-> 0]
    /\ serial = 0
    /\ running = [a \in AIs |-> FALSE]
    /\ runGen = [a \in AIs |-> 0]
    /\ wanted = [a \in AIs |-> FALSE]
    /\ reason = [a \in AIs |-> None]
    /\ facts = [a \in AIs |-> {}]
    /\ snap = [a \in AIs |-> {}]
    /\ drift = [a \in AIs |-> FALSE]
    /\ runDrift = [a \in AIs |-> FALSE]
    /\ untouched = [a \in AIs |-> FALSE]
    /\ drifts = 0
    /\ deepWanted = [a \in AIs |-> FALSE]
    /\ runDeep = [a \in AIs |-> FALSE]
    /\ reached = [a \in AIs |-> FALSE]
    /\ seen = [a \in AIs |-> {}]
    /\ events = [a \in AIs |-> 0]
    /\ contacts = [a \in AIs |-> 0]
    /\ prompts = 0

\* The AI added (ReadinessBook::track): unknown, a new generation, and a check wanted. `default`: with every default.
Add(a, f, default) ==
    /\ ~present[a] /\ serial < MaxSerial
    /\ present' = [present EXCEPT ![a] = TRUE]
    /\ shown' = [shown EXCEPT ![a] = "unknown"]
    /\ judged' = [judged EXCEPT ![a] = FALSE]
    /\ serial' = serial + 1
    /\ gen' = [gen EXCEPT ![a] = serial + 1]
    /\ running' = [running EXCEPT ![a] = FALSE]
    /\ runGen' = [runGen EXCEPT ![a] = 0]
    /\ wanted' = [wanted EXCEPT ![a] = TRUE]
    /\ reason' = [reason EXCEPT ![a] = None]
    /\ facts' = [facts EXCEPT ![a] = IF default THEN DefaultFacts ELSE f]
    /\ drift' = [drift EXCEPT ![a] = FALSE]
    /\ runDrift' = [runDrift EXCEPT ![a] = FALSE]
    /\ untouched' = [untouched EXCEPT ![a] = default]
    /\ deepWanted' = [deepWanted EXCEPT ![a] = Deep]
    /\ reached' = [reached EXCEPT ![a] = FALSE]
    /\ seen' = [seen EXCEPT ![a] = {}]
    /\ events' = [events EXCEPT ![a] = Bump(@)]
    /\ UNCHANGED <<snap, drifts, runDeep, contacts, prompts>>

\* The AI taken out (ReadinessBook::track): its entry and any check of it go.
Remove(a) ==
    /\ present[a]
    /\ present' = [present EXCEPT ![a] = FALSE]
    /\ shown' = [shown EXCEPT ![a] = "unknown"]
    /\ judged' = [judged EXCEPT ![a] = FALSE]
    /\ running' = [running EXCEPT ![a] = FALSE]
    /\ wanted' = [wanted EXCEPT ![a] = FALSE]
    /\ reason' = [reason EXCEPT ![a] = None]
    /\ untouched' = [untouched EXCEPT ![a] = FALSE]
    /\ deepWanted' = [deepWanted EXCEPT ![a] = FALSE]
    /\ UNCHANGED <<gen, serial, runGen, facts, snap, drift, runDrift, drifts, runDeep, reached, seen, events, contacts,
                   prompts>>

\* A change the server sees (ReadinessBook::changed): a new generation, checking shown at once, a check wanted.
Change(a, f) ==
    /\ present[a] /\ serial < MaxSerial
    /\ facts' = [facts EXCEPT ![a] = f]
    /\ serial' = serial + 1
    /\ gen' = [gen EXCEPT ![a] = serial + 1]
    /\ shown' = IF Fault = "silent" THEN shown ELSE [shown EXCEPT ![a] = "checking"]
    /\ wanted' = [wanted EXCEPT ![a] = TRUE]
    /\ untouched' = [untouched EXCEPT ![a] = FALSE]
    /\ deepWanted' = [deepWanted EXCEPT ![a] = Deep]
    /\ events' = [events EXCEPT ![a] = Bump(@)]
    /\ UNCHANGED <<present, judged, running, runGen, reason, snap, drift, runDrift, drifts, runDeep, reached, seen,
                   contacts, prompts>>

\* A change no one can see: the facts move, nothing in the book does.
Drift(a, f) ==
    /\ present[a] /\ drifts < MaxDrift /\ f # facts[a] /\ f \cap Provider = facts[a] \cap Provider
    /\ facts' = [facts EXCEPT ![a] = f]
    /\ drift' = [drift EXCEPT ![a] = TRUE]
    /\ runDrift' = [runDrift EXCEPT ![a] = running[a] \/ runDrift[a]]
    /\ untouched' = [untouched EXCEPT ![a] = FALSE]
    /\ drifts' = drifts + 1
    /\ events' = [events EXCEPT ![a] = Bump(@)]
    /\ UNCHANGED <<present, shown, judged, gen, serial, running, runGen, wanted, reason, snap, deepWanted, runDeep,
                   reached, seen, contacts, prompts>>

\* A check starts (ReadinessBook::due): it sees the facts as they are.
Start(a) ==
    /\ present[a] /\ wanted[a] /\ ~running[a]
    /\ running' = [running EXCEPT ![a] = TRUE]
    /\ runGen' = [runGen EXCEPT ![a] = gen[a]]
    /\ wanted' = [wanted EXCEPT ![a] = FALSE]
    /\ snap' = [snap EXCEPT ![a] = IF deepWanted[a] THEN facts[a] ELSE facts[a] \ Provider]
    /\ runDeep' = [runDeep EXCEPT ![a] = deepWanted[a]]
    /\ deepWanted' = [deepWanted EXCEPT ![a] = FALSE]
    /\ contacts' = [contacts EXCEPT ![a] = IF deepWanted[a] /\ Reaches(facts[a]) THEN Bump(@) ELSE @]
    /\ runDrift' = [runDrift EXCEPT ![a] = FALSE]
    /\ shown' = IF judged[a] THEN shown ELSE [shown EXCEPT ![a] = "checking"]
    /\ UNCHANGED <<present, judged, gen, serial, reason, facts, drift, untouched, drifts, reached, seen, events,
                   prompts>>

\* A check ends (ReadinessBook::finish): its verdict is taken when its generation is still the AI's, else dropped and
\* the AI checked again.
Finish(a) ==
    /\ present[a] /\ running[a]
    /\ running' = [running EXCEPT ![a] = FALSE]
    /\ LET eff == IF runDeep[a] THEN snap[a] ELSE snap[a] \cup seen[a] IN
       IF runGen[a] = gen[a] \/ Fault = "stale"
       THEN /\ shown' = [shown EXCEPT ![a] = Found(eff)]
            /\ judged' = [judged EXCEPT ![a] = TRUE]
            /\ reason' = [reason EXCEPT ![a] = Named(eff)]
            /\ drift' = [drift EXCEPT ![a] = runDrift[a]]
            /\ reached' = IF runDeep[a] THEN [reached EXCEPT ![a] = Deep /\ Reaches(snap[a])] ELSE reached
            /\ seen' = IF runDeep[a] THEN [seen EXCEPT ![a] = IF Reaches(snap[a]) THEN snap[a] \cap Provider ELSE {}]
                       ELSE seen
            /\ UNCHANGED <<wanted, deepWanted>>
       ELSE /\ wanted' = [wanted EXCEPT ![a] = TRUE]
            /\ deepWanted' = [deepWanted EXCEPT ![a] = @ \/ runDeep[a]]
            /\ UNCHANGED <<shown, judged, reason, drift, reached, seen>>
    /\ UNCHANGED <<present, gen, serial, runGen, facts, snap, runDrift, untouched, drifts, runDeep, events, contacts,
                   prompts>>

\* The rechecks whose time has come (ReadinessBook::tick): each of `s`, judged and idle, is wanted; what shows stays.
Tick(s) ==
    /\ Fault # "norecheck"
    /\ s # {}
    /\ \A a \in s : present[a] /\ judged[a] /\ ~running[a] /\ ~wanted[a] /\ shown[a] # "checking"
    /\ wanted' = [a \in AIs |-> IF a \in s THEN TRUE ELSE wanted[a]]
    \* Deep only while the last deep check stopped before the provider's step: it stops there again unless that is gone.
    /\ deepWanted' = [a \in AIs |-> IF a \in s THEN Deep /\ (Fault = "timed" \/ ~reached[a]) ELSE deepWanted[a]]
    /\ UNCHANGED <<present, shown, judged, gen, serial, running, runGen, reason, facts, snap, drift, runDrift,
                   untouched, drifts, runDeep, reached, seen, events, contacts, prompts>>

\* The person prompts an AI shown not ready (ReadinessBook::prompted): it is checked again, as far as the provider.
Prompt(a) ==
    /\ present[a] /\ shown[a] = "notready" /\ prompts < MaxPrompts
    /\ wanted' = [wanted EXCEPT ![a] = TRUE]
    /\ deepWanted' = [deepWanted EXCEPT ![a] = Deep]
    /\ events' = [events EXCEPT ![a] = Bump(@)]
    /\ prompts' = prompts + 1
    /\ UNCHANGED <<present, shown, judged, gen, serial, running, runGen, reason, facts, snap, drift, runDrift,
                   untouched, drifts, runDeep, reached, seen, contacts>>

Next ==
    \/ \E a \in AIs, f \in SUBSET Problems, d \in BOOLEAN : Add(a, f, d)
    \/ \E a \in AIs : Remove(a)
    \/ \E a \in AIs, f \in SUBSET Problems : Change(a, f)
    \/ \E a \in AIs, f \in SUBSET Problems : Drift(a, f)
    \/ \E a \in AIs : Start(a)
    \/ \E a \in AIs : Finish(a)
    \/ \E a \in AIs : Tick({a})
    \/ \E a \in AIs : Prompt(a)

Fairness == \A a \in AIs : WF_vars(Start(a)) /\ WF_vars(Finish(a)) /\ WF_vars(Tick({a}))

Spec == Init /\ [][Next]_vars /\ Fairness

\* ---- The properties ----

ReadyTruthful == \A a \in AIs : present[a] /\ shown[a] = "ready" => facts[a] = {} \/ drift[a]

NotReadyTruthful == \A a \in AIs : present[a] /\ shown[a] = "notready" =>
                        /\ reason[a] # None
                        /\ reason[a] \in facts[a] \/ drift[a]

DefaultsWork == \A a \in AIs : present[a] /\ untouched[a] /\ judged[a] /\ shown[a] # "checking" =>
                    shown[a] = "ready"

\* A change the server sees shows checking in the same step: no stale verdict stands through it.
ChangeShowsChecking == [][\A a \in AIs : present[a] /\ present'[a] /\ gen'[a] # gen[a] => shown'[a] = "checking"]_vars

Settles == \A a \in AIs : (present[a] /\ shown[a] = "checking") ~>
                              (~present[a] \/ shown[a] \in {"ready", "notready", "unknown"})

\* A check reaches the provider at most once for each event that could change its answer, never on the clock.
ContactsOnEvents == \A a \in AIs : contacts[a] <= events[a]

DriftCaught == \A a \in AIs : (present[a] /\ drift[a]) ~> (~present[a] \/ ~drift[a])

=============================================================================
