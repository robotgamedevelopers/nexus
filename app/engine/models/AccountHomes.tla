----------------------------- MODULE AccountHomes -----------------------------
\* Each of an AI's accounts has a home of its own (app/engine/tab_start.h home_of_account; app/drivers/rooms.h harness_home),
\* and its login lies there and nowhere else. An AI's tabs run on any of its accounts, each driver in its account's home,
\* and a tab goes from one account to another (UnifiedServerEngine::switch_session_account,
\* DriverSessionManager::create_or_update_session, end_for_account_change).
\*
\* A login holds a token that is good once. A driver that renews it has used the one in the home and holds the next one,
\* the only good one, in memory until it has stored it (Renew, Store). So a driver may not be cut between the two, and no
\* second copy of a login may be in use: the first to renew it would end the other's.
\*
\* `seen` numbers the renewals and sign-ins of an account's login: what a home holds is good when it is the last. Left out:
\* a driver killed after the seconds its end is given, one that dies by itself, and two tabs on one account, whose drivers
\* share the home and its one file as v1's do; the vendor's program keeps them apart there.
EXTENDS Naturals, FiniteSets

CONSTANTS Accounts, First, Tabs, MaxSeen,
          Fault   \* "none", or a planted defect: "shared": one home for every account; "kill": the driver that leaves an
                  \* account is killed at once; "copy": a switch copies the login it leaves to where it goes; "atonce": the
                  \* next driver starts while the one before it still ends

VARIABLES
    acct,     \* the account each tab is on
    run,      \* its driver: "none", "idle", or in a "turn"
    old,      \* the account of the driver each tab left that has not ended yet, or "no"
    files,    \* what each home holds: [a |-> the account whose login it is, n |-> which of it], or None
    seen,     \* the last of each account's logins the provider gave
    mem       \* the tab whose driver holds the last one in memory, not stored yet; "no": none

vars == <<acct, run, old, files, seen, mem>>

None == [a |-> "no", n |-> 0]
Homes == Accounts      \* an account's home goes by its name
Home(a) == IF Fault = "shared" THEN First ELSE a

Init ==
    /\ acct = [t \in Tabs |-> First] /\ run = [t \in Tabs |-> "none"] /\ old = [t \in Tabs |-> "no"]
    /\ files = [h \in Homes |-> None] /\ seen = [a \in Accounts |-> 0] /\ mem = [a \in Accounts |-> "no"]

\* The person signs `a` in, for a tab or for none: its login is moved into its home when it is whole (LoginJournal.tla).
\* Not while a driver holds a renewed one: that is over in a moment, and the person's newer login takes its place.
SignIn(a) ==
    /\ seen[a] < MaxSeen /\ mem[a] = "no"
    /\ seen' = [seen EXCEPT ![a] = @ + 1]
    /\ files' = [files EXCEPT ![Home(a)] = [a |-> a, n |-> seen[a] + 1]]
    /\ UNCHANGED <<acct, run, old, mem>>

\* A prompt: a driver starts in the home of the tab's account, once each one that a tab left there has gone.
Prompt(t) ==
    /\ run[t] # "turn" /\ (run[t] = "none" => (\A u \in Tabs : old[u] # acct[t]) \/ Fault = "atonce")
    /\ files[Home(acct[t])] # None
    /\ run' = [run EXCEPT ![t] = "turn"] /\ UNCHANGED <<acct, old, files, seen, mem>>

Answer(t) == run[t] = "turn" /\ run' = [run EXCEPT ![t] = "idle"] /\ UNCHANGED <<acct, old, files, seen, mem>>

\* The driver renews the login of its home: the one there is used up.
Renew(t) ==
    LET f == files[Home(acct[t])] IN
    /\ run[t] # "none" /\ f # None /\ mem[f.a] = "no" /\ seen[f.a] < MaxSeen
    /\ seen' = [seen EXCEPT ![f.a] = @ + 1] /\ mem' = [mem EXCEPT ![f.a] = t]
    /\ UNCHANGED <<acct, run, old, files>>

Stored(a) == [files EXCEPT ![Home(a)] = [a |-> a, n |-> seen[a]]]
Store(t) ==
    /\ run[t] # "none" /\ mem[acct[t]] = t
    /\ files' = Stored(acct[t]) /\ mem' = [mem EXCEPT ![acct[t]] = "no"] /\ UNCHANGED <<acct, run, old, seen>>

\* The tab goes to another account. Its idle driver is asked to end, and may still store; the next one starts elsewhere.
Switch(t, b) ==
    /\ b # acct[t] /\ run[t] # "turn"
    /\ run[t] = "idle" => old[t] = "no"
    /\ acct' = [acct EXCEPT ![t] = b] /\ run' = [run EXCEPT ![t] = "none"]
    /\ old' = IF run[t] = "idle" /\ Fault # "kill" THEN [old EXCEPT ![t] = acct[t]] ELSE old
    /\ mem' = IF run[t] = "idle" /\ Fault = "kill" /\ mem[acct[t]] = t THEN [mem EXCEPT ![acct[t]] = "no"] ELSE mem
    /\ files' = IF Fault = "copy" THEN [files EXCEPT ![Home(b)] = files[Home(acct[t])]] ELSE files
    /\ UNCHANGED seen

\* The same for an AI that had a turn: it is told to go on, so its next driver starts in the same step, where none that left
\* `b` still ends (else that start is Prompt's, later).
SwitchGoesOn(t, b) ==
    /\ Fault = "none" /\ b # acct[t] /\ run[t] # "turn"
    /\ run[t] = "idle" => old[t] = "no"
    /\ files[Home(b)] # None /\ \A u \in Tabs : old[u] # b
    /\ acct' = [acct EXCEPT ![t] = b] /\ run' = [run EXCEPT ![t] = "turn"]
    /\ old' = IF run[t] = "idle" THEN [old EXCEPT ![t] = acct[t]] ELSE old
    /\ UNCHANGED <<files, seen, mem>>

\* The driver that was asked to end has: it stored what it held.
Ended(t) ==
    /\ old[t] # "no" /\ old' = [old EXCEPT ![t] = "no"]
    /\ IF mem[old[t]] = t
       THEN files' = Stored(old[t]) /\ mem' = [mem EXCEPT ![old[t]] = "no"]
       ELSE UNCHANGED <<files, mem>>
    /\ UNCHANGED <<acct, run, seen>>

\* The server ends and the next one starts: every driver is asked to end, and each tab is where it was.
Restart ==
    /\ run' = [t \in Tabs |-> "none"] /\ old' = [t \in Tabs |-> "no"]
    /\ files' = [h \in Homes |-> IF \E a \in Accounts : Home(a) = h /\ mem[a] # "no"
                                 THEN LET a == CHOOSE x \in Accounts : Home(x) = h /\ mem[x] # "no" IN [a |-> a, n |-> seen[a]]
                                 ELSE files[h]]
    /\ mem' = [a \in Accounts |-> "no"] /\ UNCHANGED <<acct, seen>>

Next ==
    \/ \E a \in Accounts : SignIn(a)
    \/ \E t \in Tabs : Prompt(t) \/ Answer(t) \/ Renew(t) \/ Store(t) \/ Ended(t) \/ \E b \in Accounts : Switch(t, b) \/ SwitchGoesOn(t, b)
    \/ Restart
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ acct \in [Tabs -> Accounts] /\ run \in [Tabs -> {"none", "idle", "turn"}] /\ old \in [Tabs -> Accounts \cup {"no"}]
    /\ files \in [Homes -> [a : Accounts \cup {"no"}, n : 0..MaxSeen]] /\ seen \in [Accounts -> 0..MaxSeen]
    /\ mem \in [Accounts -> Tabs \cup {"no"}]

\* The one good login of an account that was ever signed in is in a home, or in the hands of a driver that will store it.
NeverLost == \A a \in Accounts : seen[a] > 0 =>
    \/ mem[a] # "no"
    \/ \E h \in Homes : files[h] = [a |-> a, n |-> seen[a]]
\* No account's login lies in two homes, and none in another account's.
OneHome == \A h \in Homes : files[h] # None => files[h].a = h
\* No driver starts on a login that another of the tab's own holds the next of.
NotUsedTwice == \A t \in Tabs : run[t] # "none" /\ old[t] = acct[t] => mem[acct[t]] # t
\* Every driver works on the login of the account its tab is on.
OwnLogin == \A t \in Tabs : run[t] # "none" => files[Home(acct[t])].a = acct[t]
=============================================================================
