------------------------------- MODULE AIUser -------------------------------
\* An AI run as its own Unix user (docs/ai-users.md; src/server/ai_user.h, ai_launch.cpp, ai_user_command.cpp).
\*
\* Two machines, one AI.
\*
\* The switch-over (`nexus-server ai-user switch` and `back`). The AI's folders have an owner (the person or the AI's
\* user) and may carry the person's ACL (full control, inherited). The AI runs as runsAs (ais.json's "unix_user"); a
\* driver, once started, runs as the user it was started as (driverAs) until it ends; a turn runs in that driver. A
\* switch or back is refused while a sign-in waits or the AI is at work. Both begin by holding the AI in the server
\* (held: its idle driver retired with its whole tree, no driver started while held; refused, nothing changed, if a
\* turn began meanwhile); then the folders are walked (a switch: the person's ACL, then the owner; back: every process
\* of the user ended, ais.json first, then the owner, then the ACL off, so that a back stopped half way leaves an AI that
\* runs as the person, who can write every folder; `back --finish` completes it); then the AI is let go. The hold is a lease: it
\* may run out at any moment (Expire: the command hung, or was slow), and each walk step and ais.json's write renew it
\* first, stopping the command (nothing more done) when it is gone. The rules: the person never loses the AI's folders
\* (PersonKeeps), a turn can always write the AI's folders (TurnCanWrite), and nothing of the AI runs when root walks
\* its folders or ais.json changes (NoDriverDuringWalk: a driver could swap a name for a link under the walk).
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
\* while a turn runs), "always_take" (the server's copy always written over the file), "no_hold" (the walk begun with
\* the AI neither held nor its driver ended), "no_renew" (a walk step taken without renewing the hold, which may have
\* run out mid-walk).
EXTENDS Naturals, TLC

CONSTANTS Fault, MaxToken

VARIABLES runsAs, owner, acl, driverAs, busy, signin, step, held,
          live, store, file, seeded, holders, spent

switchVars == <<runsAs, owner, acl, driverAs, busy, signin, step, held>>
loginVars == <<live, store, file, seeded, holders, spent>>
vars == <<switchVars, loginVars>>

Steps == {"idle", "hold", "acl", "chown", "apply", "release", "back_hold", "back_chown", "back_acl", "back_apply"}

TypeOK ==
    /\ runsAs \in {"person", "user"} /\ owner \in {"person", "user"} /\ acl \in BOOLEAN
    /\ driverAs \in {"none", "person", "user"} /\ busy \in BOOLEAN /\ signin \in BOOLEAN /\ step \in Steps
    /\ held \in BOOLEAN
    /\ live \in 1..MaxToken /\ store \in 0..MaxToken /\ file \in 0..MaxToken /\ seeded \in 0..MaxToken
    /\ holders \in 0..2 /\ spent \in BOOLEAN

Init ==
    /\ runsAs = "person" /\ owner = "person" /\ acl = FALSE /\ driverAs = "none" /\ busy = FALSE
    /\ signin = FALSE /\ step = "idle" /\ held = FALSE
    /\ live = 1 /\ store = 1 /\ file = 0 /\ seeded = 0 /\ holders = 0 /\ spent = FALSE

\* ---- The AI's work ----

\* A turn: in the driver that runs, else in one started as the AI runs now (none is started while the AI is held).
StartTurn ==
    /\ ~busy
    /\ driverAs = "none" => ~held
    /\ busy' = TRUE
    /\ driverAs' = IF driverAs = "none" THEN runsAs ELSE driverAs
    /\ UNCHANGED <<runsAs, owner, acl, signin, step, held, loginVars>>

EndTurn == busy /\ busy' = FALSE /\ UNCHANGED <<runsAs, owner, acl, driverAs, signin, step, held, loginVars>>

\* An idle driver ends of itself.
DriverExit ==
    /\ ~busy /\ driverAs # "none" /\ driverAs' = "none"
    /\ UNCHANGED <<runsAs, owner, acl, busy, signin, step, held, loginVars>>

SignInBegin == ~signin /\ signin' = TRUE /\ UNCHANGED <<runsAs, owner, acl, driverAs, busy, step, held, loginVars>>
SignInEnd == signin /\ signin' = FALSE /\ UNCHANGED <<runsAs, owner, acl, driverAs, busy, step, held, loginVars>>

\* ---- The switch-over (planSwitch, planBack, aiUserCommand) ----

Quiet == Fault = "no_busy_check" \/ (~busy /\ ~signin)

Switch ==
    /\ step = "idle" /\ runsAs = "person" /\ Quiet
    /\ step' = "hold"
    /\ UNCHANGED <<runsAs, owner, acl, driverAs, busy, signin, held, loginVars>>

Back ==
    /\ step = "idle" /\ runsAs = "user" /\ Quiet
    /\ step' = "back_hold"
    /\ UNCHANGED <<runsAs, owner, acl, driverAs, busy, signin, held, loginVars>>

\* `back --finish <user>`: a back the hold's lapse stopped after ais.json (the AI runs as the person, its folders not all
\* taken back yet) is run again to its end.
BackFinish ==
    /\ step = "idle" /\ runsAs = "person" /\ (owner = "user" \/ acl) /\ Quiet
    /\ step' = "back_hold"
    /\ UNCHANGED <<runsAs, owner, acl, driverAs, busy, signin, held, loginVars>>

\* The hold (Drivers::holdAI, then the command waits for `left` to be empty; back also ends the user's processes):
\* refused while a turn runs (it began after the plan), and then nothing changed; else the AI held and its idle driver
\* ended. The faulty hold holds nothing and ends nothing.
Hold ==
    /\ step \in {"hold", "back_hold"}
    /\ IF busy /\ Fault # "no_hold"
       THEN step' = "idle" /\ UNCHANGED <<driverAs, held>>
       ELSE /\ held' = (Fault # "no_hold")
            /\ driverAs' = IF Fault = "no_hold" THEN driverAs ELSE "none"
            /\ step' = IF step = "back_hold" THEN "back_apply"
                       ELSE IF Fault = "chown_first" THEN "chown" ELSE "acl"
    /\ UNCHANGED <<runsAs, owner, acl, busy, signin, loginVars>>

\* A walk step, or ais.json's write, renews the hold first (ai-user renew): gone, the command stops there.
Renewed == held \/ Fault \in {"no_hold", "no_renew"}
Stop == step' = "idle" /\ UNCHANGED <<runsAs, owner, acl, driverAs, busy, signin, held, loginVars>>

GrantAcl ==
    /\ step = "acl"
    /\ IF Renewed
       THEN /\ acl' = TRUE
            /\ step' = IF Fault = "chown_first" THEN "apply" ELSE "chown"
            /\ UNCHANGED <<runsAs, owner, driverAs, busy, signin, held, loginVars>>
       ELSE Stop

Chown ==
    /\ step = "chown"
    /\ IF Renewed
       THEN /\ owner' = "user"
            /\ step' = IF Fault = "chown_first" THEN "acl" ELSE "apply"
            /\ UNCHANGED <<runsAs, acl, driverAs, busy, signin, held, loginVars>>
       ELSE Stop

Apply ==
    /\ step = "apply"
    /\ IF Renewed
       THEN runsAs' = "user" /\ step' = "release" /\ UNCHANGED <<owner, acl, driverAs, busy, signin, held, loginVars>>
       ELSE Stop

BackChown ==
    /\ step = "back_chown"
    /\ IF Renewed
       THEN owner' = "person" /\ step' = "back_acl" /\ UNCHANGED <<runsAs, acl, driverAs, busy, signin, held, loginVars>>
       ELSE Stop

BackAcl ==
    /\ step = "back_acl"
    /\ IF Renewed
       THEN acl' = FALSE /\ step' = "release" /\ UNCHANGED <<runsAs, owner, driverAs, busy, signin, held, loginVars>>
       ELSE Stop

BackApply ==
    /\ step = "back_apply"
    /\ IF Renewed
       THEN runsAs' = "person" /\ step' = "back_chown" /\ UNCHANGED <<owner, acl, driverAs, busy, signin, held, loginVars>>
       ELSE Stop

\* The hold's lease runs out unrenewed (Drivers::serve lets the AI go): at any moment, the walk's included.
Expire ==
    /\ held /\ held' = FALSE
    /\ UNCHANGED <<runsAs, owner, acl, driverAs, busy, signin, step, loginVars>>

\* Let go (Drivers::releaseAI): its next turn starts a driver as it runs now.
Release ==
    /\ step = "release" /\ held' = FALSE /\ step' = "idle"
    /\ UNCHANGED <<runsAs, owner, acl, driverAs, busy, signin, loginVars>>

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
    \/ Switch \/ Back \/ BackFinish \/ Hold \/ GrantAcl \/ Chown \/ Apply \/ BackChown \/ BackAcl \/ BackApply \/ Release \/ Expire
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

\* Nothing of the AI runs, and it is held, whenever root changes its folders or ais.json changes whom it runs as: with
\* the hold's expiry modelled, an action property (a lapse may leave the command at a walk step, which then stops).
NoDriverDuringWalk ==
    [][(owner' # owner \/ acl' # acl \/ runsAs' # runsAs) => (held /\ driverAs = "none")]_vars

\* A switch or back begins only with no turn running and no sign-in waiting.
SwitchOnlyQuiet == [][(step = "idle" /\ step' # "idle") => (~busy /\ ~signin)]_vars
=============================================================================
