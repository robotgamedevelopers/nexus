------------------------------- MODULE AIUser -------------------------------
\* An AI run as its own Unix user (docs/ai-users.md; src/server/ai_user.h, ai_launch.cpp, ai_user_command.cpp).
\*
\* Two machines, one AI.
\*
\* The switch-over (`nexus-server ai-user switch` and `back`). The AI's folders have an owner (the person or the AI's
\* user) and may carry the person's ACL (full control, inherited). The AI runs as runsAs (ais.json's "unix_user"); a
\* driver, once started, runs as the user it was started as (driverAs) until it ends; a turn runs in that driver. A
\* switch is refused while a sign-in waits or the AI is at work, then runs its plan's commands in order: the person's
\* ACL, then the owner, then ais.json, then the idle driver retired. Back is ais.json first, the driver retired, then
\* the owner and the ACL taken off. The rules: the person never loses the AI's folders (PersonKeeps), and a turn can
\* always write the AI's folders (TurnCanWrite).
\*
\* The login a launch hands over (spawnAsUser, launchMain). The provider accepts one token, live; a harness that renews
\* it makes live the next one, and a token used after that is spent (the account's login ended under it: the rule
\* "never spend a login token twice"). The server's copy is store; the copy in the AI user's harness home is file
\* (0: none); seeded, the token the launch that wrote file last had from the server. The first launch to hold the
\* account seeds the file (Seed: keep a renewal left by a launch cut before it sent it back, else write the server's
\* copy), the others join it; a renewal is sent back and taken (store = file); the last to leave takes the file away
\* when the server holds what it holds. A crash ends every launch and leaves the file. A sign-in (only with no launch
\* holding the account) makes a new live token, in the store. The rules: no token is ever spent (NeverSpent), and the
\* live token is always held somewhere (LiveKept).
\*
\* Fault, for the reversed witnesses: "chown_first" (the owner before the ACL), "no_busy_check" (a switch or back
\* while a turn runs), "always_take" (the server's copy always written over the file), "back_chown_first" (back takes
\* the folders before it retires the driver).
EXTENDS Naturals, TLC

CONSTANTS Fault, MaxToken

VARIABLES runsAs, owner, acl, driverAs, busy, signin, step,
          live, store, file, seeded, holders, spent

switchVars == <<runsAs, owner, acl, driverAs, busy, signin, step>>
loginVars == <<live, store, file, seeded, holders, spent>>
vars == <<switchVars, loginVars>>

Steps == {"idle", "acl", "chown", "apply", "retire", "back_retire", "back_chown", "back_acl"}

TypeOK ==
    /\ runsAs \in {"person", "user"} /\ owner \in {"person", "user"} /\ acl \in BOOLEAN
    /\ driverAs \in {"none", "person", "user"} /\ busy \in BOOLEAN /\ signin \in BOOLEAN /\ step \in Steps
    /\ live \in 1..MaxToken /\ store \in 0..MaxToken /\ file \in 0..MaxToken /\ seeded \in 0..MaxToken
    /\ holders \in 0..2 /\ spent \in BOOLEAN

Init ==
    /\ runsAs = "person" /\ owner = "person" /\ acl = FALSE /\ driverAs = "none" /\ busy = FALSE
    /\ signin = FALSE /\ step = "idle"
    /\ live = 1 /\ store = 1 /\ file = 0 /\ seeded = 0 /\ holders = 0 /\ spent = FALSE

\* ---- The AI's work ----

\* A turn: in the driver that runs, else in one started as the AI runs now.
StartTurn ==
    /\ ~busy
    /\ busy' = TRUE
    /\ driverAs' = IF driverAs = "none" THEN runsAs ELSE driverAs
    /\ UNCHANGED <<runsAs, owner, acl, signin, step, loginVars>>

EndTurn == busy /\ busy' = FALSE /\ UNCHANGED <<runsAs, owner, acl, driverAs, signin, step, loginVars>>

\* An idle driver ends of itself.
DriverExit ==
    /\ ~busy /\ driverAs # "none" /\ driverAs' = "none"
    /\ UNCHANGED <<runsAs, owner, acl, busy, signin, step, loginVars>>

SignInBegin == ~signin /\ signin' = TRUE /\ UNCHANGED <<runsAs, owner, acl, driverAs, busy, step, loginVars>>
SignInEnd == signin /\ signin' = FALSE /\ UNCHANGED <<runsAs, owner, acl, driverAs, busy, step, loginVars>>

\* ---- The switch-over (planSwitch, planBack, aiUserCommand) ----

Quiet == Fault = "no_busy_check" \/ (~busy /\ ~signin)

Switch ==
    /\ step = "idle" /\ runsAs = "person" /\ Quiet
    /\ step' = IF Fault = "chown_first" THEN "chown" ELSE "acl"
    /\ UNCHANGED <<runsAs, owner, acl, driverAs, busy, signin, loginVars>>

GrantAcl ==
    /\ step = "acl" /\ acl' = TRUE
    /\ step' = IF Fault = "chown_first" THEN "apply" ELSE "chown"
    /\ UNCHANGED <<runsAs, owner, driverAs, busy, signin, loginVars>>

Chown ==
    /\ step = "chown" /\ owner' = "user"
    /\ step' = IF Fault = "chown_first" THEN "acl" ELSE "apply"
    /\ UNCHANGED <<runsAs, acl, driverAs, busy, signin, loginVars>>

Apply ==
    /\ step = "apply" /\ runsAs' = "user" /\ step' = "retire"
    /\ UNCHANGED <<owner, acl, driverAs, busy, signin, loginVars>>

\* The idle drivers retired (Drivers::retireAI): refused while a turn runs, when the command says so and stops.
Retire ==
    /\ step = "retire"
    /\ IF busy THEN UNCHANGED driverAs ELSE driverAs' = "none"
    /\ step' = "idle"
    /\ UNCHANGED <<runsAs, owner, acl, busy, signin, loginVars>>

Back ==
    /\ step = "idle" /\ runsAs = "user" /\ Quiet
    /\ runsAs' = "person"
    /\ step' = IF Fault = "back_chown_first" THEN "back_chown" ELSE "back_retire"
    /\ UNCHANGED <<owner, acl, driverAs, busy, signin, loginVars>>

\* Back's retire: the folders are taken only once no driver runs as the user (a turn that started in the moment
\* before keeps them: the command stops and says so; it is modelled as waiting for the turn).
BackRetire ==
    /\ step = "back_retire" /\ ~busy
    /\ driverAs' = "none" /\ step' = "back_chown"
    /\ UNCHANGED <<runsAs, owner, acl, busy, signin, loginVars>>

BackChown ==
    /\ step = "back_chown" /\ owner' = "person" /\ step' = "back_acl"
    /\ UNCHANGED <<runsAs, acl, driverAs, busy, signin, loginVars>>

BackAcl ==
    /\ step = "back_acl" /\ acl' = FALSE
    /\ step' = IF Fault = "back_chown_first" THEN "back_retire" ELSE "idle"
    /\ UNCHANGED <<runsAs, owner, driverAs, busy, signin, loginVars>>

BackRetireLate ==   \* the faulty order's retire, after the folders went
    /\ Fault = "back_chown_first" /\ step = "back_retire" /\ ~busy
    /\ driverAs' = "none" /\ step' = "idle"
    /\ UNCHANGED <<runsAs, owner, acl, busy, signin, loginVars>>

\* ---- The login a launch hands over (seedDecision, launchMain, serveChannel) ----

Keep == file # 0 /\ seeded # 0 /\ store = seeded /\ file # seeded

Launch ==
    /\ holders = 0
    /\ holders' = 1
    /\ IF Fault # "always_take" /\ Keep
       THEN /\ store' = file /\ seeded' = file /\ UNCHANGED file   \* kept, and sent back at once
       ELSE /\ file' = store /\ seeded' = store /\ UNCHANGED store
    /\ UNCHANGED <<live, spent, switchVars>>

Join == holders = 1 /\ holders' = 2 /\ UNCHANGED <<live, store, file, seeded, spent, switchVars>>

\* The harness uses the token in its file (a turn).
Use ==
    /\ holders > 0 /\ file # 0
    /\ spent' = (spent \/ file # live)
    /\ UNCHANGED <<live, store, file, seeded, holders, switchVars>>

\* The harness renews it: the provider's next token, written to the file.
Renew ==
    /\ holders > 0 /\ file = live /\ live < MaxToken
    /\ live' = live + 1 /\ file' = live + 1
    /\ UNCHANGED <<store, seeded, holders, spent, switchVars>>

\* A renewal sent back and taken by the server (its ok): the server's copy, and the seeded stamp, are it.
SendBack ==
    /\ holders > 0 /\ file # 0 /\ file # store
    /\ store' = file /\ seeded' = file
    /\ UNCHANGED <<live, file, holders, spent, switchVars>>

\* A launch ends; the last takes the file away when the server holds it.
Leave ==
    /\ holders > 0 /\ holders' = holders - 1
    /\ IF holders = 1 /\ file = store THEN file' = 0 /\ seeded' = 0 ELSE UNCHANGED <<file, seeded>>
    /\ UNCHANGED <<live, store, spent, switchVars>>

\* Every launch cut (sudo and the launcher killed, the machine down): the file stays as it is.
Crash == holders > 0 /\ holders' = 0 /\ UNCHANGED <<live, store, file, seeded, spent, switchVars>>

\* A sign-in, as the person, with no launch on the account: a new login, in the server's store.
SignIn ==
    /\ holders = 0 /\ live < MaxToken
    /\ live' = live + 1 /\ store' = live + 1
    /\ UNCHANGED <<file, seeded, holders, spent, switchVars>>

Next ==
    \/ StartTurn \/ EndTurn \/ DriverExit \/ SignInBegin \/ SignInEnd
    \/ Switch \/ GrantAcl \/ Chown \/ Apply \/ Retire \/ Back \/ BackRetire \/ BackChown \/ BackAcl \/ BackRetireLate
    \/ Launch \/ Join \/ Use \/ Renew \/ SendBack \/ Leave \/ Crash \/ SignIn

Spec == Init /\ [][Next]_vars

\* ---- The rules ----

\* The person never loses the AI's folders: they are the person's, or carry the person's ACL.
PersonKeeps == owner = "person" \/ acl

\* A turn can write the AI's folders: they are its user's, or it runs as the person and the person's ACL is there.
TurnCanWrite == busy => (driverAs = owner \/ (driverAs = "person" /\ acl))

\* No token is ever used after the provider moved past it.
NeverSpent == ~spent

\* The live token is always somewhere nexus can hand it over from.
LiveKept == live = store \/ live = file

\* A switch or back begins only with no turn running and no sign-in waiting.
SwitchOnlyQuiet == [][(step = "idle" /\ step' # "idle") => (~busy /\ ~signin)]_vars
=============================================================================
