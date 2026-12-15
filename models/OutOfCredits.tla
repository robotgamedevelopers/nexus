---------------------------- MODULE OutOfCredits ----------------------------
(***************************************************************************)
(* Out of credits (Glenn, 2026-11-30: "It is important to show a dark red  *)
(* bubble "Out of credits" with bold white text when an AI is out of       *)
(* credits.", "once this is up, i don't want to see additional reports or *)
(* text about being out of credits, just keep the cursor red.", "check    *)
(* that we're still otu of credits, if so, pulse the red cursor while you  *)
(* are working, and stop. red." and "if we are no longer out of credits,  *)
(* return to blue and remove the "Out of credits" bubble").                *)
(*                                                                         *)
(* Held (the owner, 2026-11-30: "I'd like to use use the account          *)
(* ethically, without attempting to circumvent any limits or try to put   *)
(* any additional load onto anthropic's services."): out, with a reset     *)
(* time the harness gave that has not come, no turn opens on the account   *)
(* but the person's own prompt, sent or queued. A wake, a bus message, a *)
(* goal reminder and a recovery (Server) wait for the reset time. With no *)
(* reset time, a prompt or a wake is the check, as before.                 *)
(*                                                                         *)
(* One session end to end: the server's supervisor (src/server/          *)
(* supervisor.cpp with server/credits.h: out at rotationExhausted after a  *)
(* usage limit, back when a turn is answered with no error, held while    *)
(* creditsHeld), the effects that reach the transcript                     *)
(* (shownInTranscript), and what the window draws (sync::withCredits,      *)
(* cursorLook; view.cpp's one bubble while out).                           *)
(*                                                                         *)
(* credits: "have" or "out". held: out with a reset time ahead. open: a   *)
(* turn runs (while out, it is the check). errored: the last turn ended in *)
(* an error besides the usage limit (the limit's own is no break).         *)
(* bubbles: the "Out of credits" bubbles the window shows. said:           *)
(* transcript entries about credits added while out (the usage limit's     *)
(* error, the rotation's notice): none may be. sent: turns the person did  *)
(* not type opened while held: none may be.                                *)
(*                                                                         *)
(* The reset kept, the account named, the switch (Glenn, 2026-11-30: the  *)
(* bubble "initially had the resets at, but then it went away", "Out of   *)
(* credits on <account email>", and a switch of account takes the red     *)
(* away). reset: the reset time the bubble shows and the hold keeps,      *)
(* "none" (the harness gave none), "ahead" (not come) or "past". given: a *)
(* ghost, the newest reset time the harness gave since the account ran    *)
(* out; a report with no time leaves it. account: the session's account.  *)
(* outOn: the account the bubble names. blockedOn: the account whose limit *)
(* holds starting (Supervisor::held_ after rotationExhausted), whose      *)
(* queued prompts wait behind it.                                          *)
(*                                                                         *)
(* The check at a switch (Glenn, 2026-12-01: "when you switch, could you   *)
(* please check to see if the account has credits -- and if it does, go to *)
(* a blue prompt (knight rider), otherwise, update the 'Out of credits'    *)
(* red dialog for the latest selected account."; "My own switch is an ask  *)
(* for the credits on teh account. yes. correct."; and of an answer kept:  *)
(* "the exception being I think if the account reset time has arrived!").  *)
(* The hub's part (src/sync/credit_checks.h, Hub::set, Hub::usageLooked,   *)
(* Hub::reportLimit, Hub::reportAnswered, Hub::creditsTick, and the view   *)
(* Hub::refresh composes). known: the answer that stands for each account, *)
(* "unknown", "have" or "out", from a lookup's result or a turn's own      *)
(* evidence. kreset: the reset time an "out" answer gave, "none" or        *)
(* "ahead" ("past" only in a broken mode: the answer stands no more once   *)
(* its time arrives). fresh: the accounts whose answer is still used again *)
(* without asking (the reuse time). watch: the account the session watches *)
(* since a person switched it there, "none" once a turn opens with no      *)
(* bubble shown, the turn is answered, or the account changes. shownOn:    *)
(* the account whose answer the session's bubble is drawn from, "none"     *)
(* with no such bubble (the supervisor's own bubble is `bubbles`). flying: *)
(* the accounts with a lookup in flight. A bubble from an answer holds     *)
(* nothing (HeldOnlyWhileOut): the person's prompt is the check.           *)
(*                                                                         *)
(* Bugs this module reproduces as reversed witnesses (witnesses/):        *)
(*   WCreditsStack  each limit added a bubble: OneBubble rejects it.       *)
(*   WCreditsSaid   a limit while out was told in the transcript (the     *)
(*                  rotation's "no other signed-in account" notice):       *)
(*                  NothingSaidWhileOut rejects it.                        *)
(*   WCreditsStays  the bubble stayed once a turn was answered:            *)
(*                  BubbleOnlyWhileOut rejects it.                         *)
(*   WCreditsSent   a wake or a bus message opened a turn before the reset *)
(*                  time (the server before the hold, which logged the     *)
(*                  same limit about 70 times): NothingSentWhileHeld       *)
(*                  rejects it.                                            *)
(*   WCreditsResetLost  a later limit that gave no time wrote "none" over *)
(*                  the known time (Credits::limitReported before it): the *)
(*                  bubble lost "Resets at" and the hold ended: ResetKept  *)
(*                  and HeldWhileAhead reject it.                          *)
(*   WCreditsSwitch a switch of account kept the old account's bubble and *)
(*                  hold (Supervisor::setAccount before it): AccountNamed  *)
(*                  rejects it.                                            *)
(*   WCreditsBlocked the same switch kept the limit's hold on starting, so *)
(*                  the person's queued prompts never went on the new      *)
(*                  account: BlockedOnlyByItsAccount rejects it.           *)
(*   WCreditsStale  a lookup's result for the account the session left     *)
(*                  painted its bubble (a result kept per session and     *)
(*                  applied when it lands): BubbleOnItsAccount rejects it. *)
(*   WCreditsBlind  the server before the check, which showed nothing      *)
(*                  until a prompt reached the limit: FreshOutIsShown      *)
(*                  rejects it.                                            *)
(*   WCreditsUnknown a lookup that failed painted the bubble:              *)
(*                  ShownIsKnownOut rejects it.                            *)
(*   WCreditsPastReset an "out" answer kept, and shown, after its reset    *)
(*                  time arrived: NoBubblePastReset rejects it.            *)
(*   WCreditsModelOut a model's own limit taken as the account's (Glenn,   *)
(*                  2026-12-02: "You're out of usage credits. Switch to    *)
(*                  another model to continue." read as a usage limit; the *)
(*                  account pinned, the bubble red, and the session "still *)
(*                  out of credits" after /model opus):                    *)
(*                  NoAccountOutForModel rejects it.                       *)
(*   WCreditsModelKept a /model to another model kept the model limit's   *)
(*                  hold on the work: HoldOnItsModel rejects it.           *)
(*                                                                         *)
(* The model limit (Glenn, 2026-12-02: "seeing as in this session YOU ARE  *)
(* THE SAME ACCOUNT", "If you are out of fable on Claude, please           *)
(* automatically switch to opus." and "(and put up a notification)").      *)
(* model: the session's model, "fable" or "opus" (Claude's; the Fable     *)
(* limit is only on the Claude account, "first"). pending: the interrupted *)
(* work held by a model limit (DriverState::modelLimitPending), never the  *)
(* account. modelOut: a ghost, the times a model limit marked the account  *)
(* out of credits: none may be. The server's switch (AutoSwitch,           *)
(* Hub::switchModelAfterLimit, when the policy says so) and the person's   *)
(* /model to another model (SwitchModel, Hub::set) both end the hold, and  *)
(* the work goes on on the new model at once; an effort change alone       *)
(* changes none of this (no action).                                       *)
(*                                                                         *)
(* A provider's stated wait (the owner, 2026-11-30, the same words as     *)
(* Held): a turn that ends in a rate limit or an overload (the driver's   *)
(* rate-limit, after the harness's own retries; Throttle) with a time to   *)
(* come back holds the same until that time, with no bubble and nothing   *)
(* said: only the person's own prompt goes. Nexus retries nothing on top  *)
(* (Supervisor.tla NoRecoveryForThrottle). waits: that wait is ahead      *)
(* (Credits::waits). due: something the person did not ask for came       *)
(* while held or waiting and is kept to go after (Arrive): a wake the      *)
(* supervisor keeps (Supervisor::heldWake_) or a bus message left in its   *)
(* inbox. Once nothing holds, it goes (Deliver); a turn the person opens   *)
(* takes a kept wake (the driver gives that turn what it held), and a     *)
(* restart or a new driver drops it, while a bus message stays.           *)
(*   WCreditsWaitSent  a wake or a bus message opened a turn before the   *)
(*                  provider's stated wait passed (the server before the  *)
(*                  wait was held): NothingSentWhileHeld rejects it.      *)
(*   WCreditsWaitStuck what came during the wait was kept and never went  *)
(*                  once it passed: HeldDeliversAfterWait rejects it.     *)
(*                                                                         *)
(* /usage never answers with a wait (Glenn, 2026-12-07, of "Looking up    *)
(* usage now (up to 15 s); ask /usage again in a moment": "that's also    *)
(* not OK"; and "as long as it doesn't block me"). asking: the accounts   *)
(* a /usage waits on, asked with no reading to show while its lookup runs *)
(* (Hub::pendingUsage_): answered when that lookup ends (ResultWith), or  *)
(* past its time limit (TimeWith), and by nothing else; nothing waits on  *)
(* it.                                                                     *)
(*   WCreditsUnanswered a lookup's end left the /usage waiting on it      *)
(*                  unanswered: AnswerWaitsOnLookup rejects it.           *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

Looks == {"grey", "pulse", "red", "none"}
Accounts == {"first", "second"}
Resets == {"none", "ahead", "past"}
Verdicts == {"unknown", "have", "out"}

Models == {"fable", "opus"}

VARIABLES credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn,
          known, kreset, fresh, watch, shownOn, flying, asking, model, pending, modelOut, waits, due,
          mailed, checked

waitVars == <<waits, due>>
supVars == <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits, due>>
hubVars == <<known, kreset, fresh, watch, shownOn, flying, asking>>
modelVars == <<model, pending, modelOut>>
vars == <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn,
          known, kreset, fresh, watch, shownOn, flying, asking, model, pending, modelOut, waits, due, mailed, checked>>
mailVars == <<mailed, checked>>

TypeOK ==
    /\ credits \in {"have", "out"} /\ held \in BOOLEAN /\ open \in BOOLEAN /\ errored \in BOOLEAN
    /\ bubbles \in Nat /\ said \in Nat /\ sent \in Nat
    /\ reset \in Resets /\ given \in Resets /\ account \in Accounts /\ outOn \in Accounts \cup {"none"}
    /\ blockedOn \in Accounts \cup {"none"}
    /\ known \in [Accounts -> Verdicts] /\ kreset \in [Accounts -> Resets] /\ fresh \subseteq Accounts
    /\ watch \in Accounts \cup {"none"} /\ shownOn \in Accounts \cup {"none"} /\ flying \subseteq Accounts
    /\ asking \subseteq Accounts
    /\ model \in Models /\ pending \in BOOLEAN /\ modelOut \in Nat
    /\ waits \in BOOLEAN /\ due \in BOOLEAN
    /\ mailed \in Nat /\ checked \in BOOLEAN

\* The session shows the bubble while no turn runs: its own turn's limit (the supervisor's), or the answer about the
\* account it watches. While a turn runs (`open`), the bubble hides and the cursor pulses blue as it tries (the owner,
\* 2026-12-06: TryingIsBlue; witness WCreditsTrying, "trying", is the earlier rule that kept the bubble up with no
\* cursor while checking).
ShowsOutWith(mode) ==
    IF mode = "trying" THEN credits = "out" \/ shownOn # "none"
    ELSE ~open /\ (credits = "out" \/ shownOn # "none")
ShowsOut == ShowsOutWith("fixed")

\* The look of the state cursor (sync::withCredits over cursorFrom, then cursorLook): while a turn runs (`o`), the
\* blue strip pulses ("pulse"); at rest while out, the red pip under the red bubble (Glenn, 2026-12-10: "When an AI is
\* out of credits, they should have a red prompt"; 2026-12-12: "back to the same red cursor, red out of credits
\* notice", which supersede 2026-12-10's grey pip, re-5627d95c); otherwise as GreyCursor.tla draws it (an error is
\* red, idle is grey). The "trying" mode keeps the rule
\* before 2026-12-06 for its witness, as it was. This model has no crash: a driver that is broken while out stays red (Supervisor::shownActivity), which
\* supervisor_unit_credits_cursor checks.
LookOfWith(mode, c, o, e) ==
    IF mode = "trying"
    THEN IF c = "out" THEN (IF ~o /\ e THEN "red" ELSE "none")
         ELSE IF o THEN "pulse"
         ELSE IF e THEN "red"
         ELSE "grey"
    ELSE IF o THEN "pulse"
         ELSE IF e THEN "red"
         ELSE IF c = "out" THEN "red"
         ELSE "grey"
LookOf(c, o, e) == LookOfWith("fixed", c, o, e)
LookWith(mode) == LookOfWith(mode, IF ShowsOutWith(mode) THEN "out" ELSE "have", open, errored)
Look == LookWith("fixed")

\* Nothing of the credits: what the credits being back, a restart or a switch leaves.
Cleared ==
    /\ credits' = "have" /\ held' = FALSE /\ bubbles' = 0 /\ reset' = "none" /\ given' = "none" /\ outOn' = "none"
    /\ blockedOn' = "none" /\ waits' = FALSE

\* ---- What the hub knows ----

\* An answer about `a` that claims something: it stands, fresh. An "out" keeps the reset time already known when the
\* new answer gives none (ResetKept, for the hub's part).
Learn(a, v, r) ==
    /\ known' = [known EXCEPT ![a] = v]
    /\ kreset' = [kreset EXCEPT ![a] = IF v # "out" THEN "none"
                                       ELSE IF r = "ahead" THEN "ahead"
                                       ELSE IF known[a] = "out" THEN kreset[a] ELSE "none"]
    /\ fresh' = fresh \cup {a}

\* The reset times of the accounts in S arrive: their "out" answers stand no more, and a bubble drawn from one goes.
\* "pastreset": the hub that kept the answer, and the bubble, after its time.
Expire(S, mode) ==
    IF mode = "pastreset"
    THEN /\ kreset' = [a \in Accounts |-> IF a \in S THEN "past" ELSE kreset[a]]
         /\ UNCHANGED <<known, shownOn>>
    ELSE /\ known' = [a \in Accounts |-> IF a \in S THEN "unknown" ELSE known[a]]
         /\ kreset' = [a \in Accounts |-> IF a \in S THEN "none" ELSE kreset[a]]
         /\ shownOn' = IF shownOn \in S THEN "none" ELSE shownOn

AheadKnown == {a \in Accounts : known[a] = "out" /\ kreset[a] = "ahead"}

Init ==
    /\ credits = "have" /\ held = FALSE /\ open = FALSE /\ errored = FALSE /\ bubbles = 0 /\ said = 0 /\ sent = 0
    /\ reset = "none" /\ given = "none" /\ account \in Accounts /\ outOn = "none" /\ blockedOn = "none"
    /\ known = [a \in Accounts |-> "unknown"] /\ kreset = [a \in Accounts |-> "none"] /\ fresh = {}
    /\ watch = "none" /\ shownOn = "none" /\ flying = {} /\ asking = {}
    /\ model = "fable" /\ pending = FALSE /\ modelOut = 0
    /\ waits = FALSE /\ due = FALSE
    /\ mailed = 0 /\ checked = FALSE

\* A turn opens: with no bubble shown from an answer it is the check, and the watch is over, so that no later answer
\* paints over work that runs; a bubble shown stays through the check.
Opens == watch' = IF shownOn # "none" THEN watch ELSE "none"

\* The bubble may go while a turn runs (its reset time arrives, a newer answer says the account has credits): the turn
\* is the check from there, and the watch goes with the bubble.
Unwatch == watch' = IF open /\ shownOn' = "none" THEN "none" ELSE watch

\* The person's own prompt opens a turn: while out, it is the check, held or not, and it goes during a stated wait too.
\* It lifts the limit's hold on starting. A wake kept for later is that turn's (the driver gives it what it held); a bus
\* message kept stays in its inbox.
Prompt ==
    /\ ~open /\ ~pending /\ open' = TRUE /\ errored' = FALSE /\ blockedOn' = "none"
    /\ Opens
    /\ due' \in {due, FALSE}
    /\ UNCHANGED <<credits, held, bubbles, said, sent, reset, given, account, outOn, waits>>
    /\ UNCHANGED <<known, kreset, fresh, shownOn, flying, asking>>
    /\ UNCHANGED modelVars

\* A turn the person did not ask for opens (a wake, a goal reminder, a recovery; another AI's message is MailTurnWith,
\* and never opens one while out but as the check at a reset time): only while not held
\* and no stated wait is ahead (Supervisor::creditsHeld). It may be what was kept (due), or another. "sent": the server
\* before the hold, which opened it anyway while held; "waitsent": the server before the stated wait was held, which
\* opened it while that wait was ahead. "stuck": the server that kept what came and never sent it.
ServerTurnWith(mode) ==
    /\ ~open /\ ~pending /\ (~held \/ mode = "sent") /\ (~waits \/ mode = "waitsent")
    /\ open' = TRUE /\ errored' = FALSE /\ blockedOn' = "none"
    /\ sent' = IF held \/ waits THEN sent + 1 ELSE sent
    /\ due' \in IF mode = "stuck" THEN {due} ELSE {due, FALSE}
    /\ Opens
    /\ UNCHANGED <<credits, held, bubbles, said, reset, given, account, outOn, waits>>
    /\ UNCHANGED <<known, kreset, fresh, shownOn, flying, asking>>
    /\ UNCHANGED modelVars

\* Another AI's message (Supervisor::bus; Drivers::preparePrompt, busHeld). While out of credits only the person's
\* prompt checks the account (Glenn, 2026-12-12: "She should STAY in the red out of credit state"): another AI's
\* message never goes into the turn that checks, and opens no turn, but one: once the reset time the harness gave has
\* come, the first message is the check (`checked` from then until the credits are back or a new reset time is
\* ahead), and if the account is still out, the same red comes back with nothing said, as after the person's check.
\* `mailed` counts the messages that reached the account against this rule. "mailout": the server before it (Emma,
\* 2026-12-12), which wrote 28 messages into her check turn, each answered "Your AI credits balance is too low to
\* continue.".
MayMail == credits = "out" /\ reset = "past" /\ ~checked

\* Into the turn that runs.
MailWith(mode) ==
    /\ open /\ ~pending /\ ~held /\ ~waits /\ (credits = "have" \/ mode = "mailout")
    /\ mailed' = IF credits = "out" THEN mailed + 1 ELSE mailed
    /\ UNCHANGED <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits, due>>
    /\ UNCHANGED <<checked>>
    /\ UNCHANGED hubVars
    /\ UNCHANGED modelVars

\* A turn of its own.
MailTurnWith(mode) ==
    /\ ~open /\ ~pending /\ ~held /\ ~waits /\ (credits = "have" \/ MayMail \/ mode = "mailout")
    /\ open' = TRUE /\ errored' = FALSE /\ blockedOn' = "none"
    /\ mailed' = IF credits = "out" /\ ~MayMail THEN mailed + 1 ELSE mailed
    /\ checked' = (checked \/ credits = "out")
    /\ due' \in {due, FALSE}
    /\ Opens
    /\ UNCHANGED <<credits, held, bubbles, said, sent, reset, given, account, outOn, waits>>
    /\ UNCHANGED <<known, kreset, fresh, shownOn, flying, asking>>
    /\ UNCHANGED modelVars

\* Every other step: no message of another AI's; the check a reset time allows is new again once the credits are back
\* or a new reset time is ahead (Supervisor::finish).
MailKept ==
    /\ mailed' = mailed
    /\ checked' = IF credits' = "have" \/ held' THEN FALSE ELSE checked

\* What was kept goes: the turn the person did not ask for, once nothing holds.
DeliverWith(mode) == ServerTurnWith(mode) /\ due /\ ~due'

\* What was kept goes while a turn the person opened runs, once nothing holds: a bus message the inbox tries again is
\* taken into that turn (steered, or waiting as the next prompt). A kept wake is gone by then: the turn took it.
Queue ==
    /\ open /\ ~pending /\ ~held /\ ~waits /\ due /\ due' = FALSE
    /\ UNCHANGED <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits>>
    /\ UNCHANGED hubVars
    /\ UNCHANGED modelVars

\* Something the person did not ask for comes while held or while a stated wait is ahead, and is kept to go after it:
\* a wake the supervisor keeps, or a bus message Drivers refuses, which stays in its inbox and is tried again. Nothing
\* opens and nothing shows.
Arrive ==
    /\ (held \/ waits) /\ ~due /\ due' = TRUE
    /\ UNCHANGED <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits>>
    /\ UNCHANGED hubVars
    /\ UNCHANGED modelVars

\* Time passes. The reset time the harness gave the supervisor comes (h): the credit hold lifts and interrupted work
\* or a kept wake may resume once ticked (ServerTurnWith / DeliverWith / LiftCreditHold), while credits remain out
\* until a turn is answered. The wait the provider stated passes (w): it holds nothing any more. The reset
\* times of the "out" answers in S arrive: those answers stand no more and their bubble goes, inside the reuse time or
\* not. The answers in F leave the reuse time: they are asked for again at the next switch, and a bubble already shown
\* stays. The /usage in A waited past its lookup's time limit: each is answered. What was kept stays kept: it goes by
\* Deliver.
TimeWith(mode) ==
    \E h \in BOOLEAN, w \in BOOLEAN, S \in SUBSET AheadKnown, F \in SUBSET fresh, A \in SUBSET asking :
        /\ h => held
        /\ w => waits
        /\ h \/ w \/ S # {} \/ F # {} \/ A # {}
        /\ IF h THEN /\ held' = FALSE /\ reset' = "past"
                     /\ given' = IF given = reset THEN "past" ELSE given
                ELSE UNCHANGED <<held, reset, given>>
        /\ waits' = IF w THEN FALSE ELSE waits
        /\ Expire(S, mode)
        /\ fresh' = IF mode = "pastreset" THEN fresh \ F ELSE (fresh \ S) \ F
        /\ Unwatch
        \* A /usage that waited past its lookup's time limit and a margin is answered without it (Hub::creditsTick):
        \* the lookup still runs, and its end answers no one.
        /\ asking' = asking \ A
        /\ UNCHANGED <<credits, open, errored, bubbles, said, sent, account, outOn, blockedOn, flying, due>>
        /\ UNCHANGED modelVars

\* Real turn progress (text, tool use, or sub-agents spawned) proves the account has credits while the turn still runs:
\* the credits are back, the bubble goes, and a stated wait is over. "stays": the window before it kept the bubble.
ProgressWith(mode) ==
    /\ open /\ open' = TRUE /\ ~errored /\ errored' = FALSE
    /\ IF mode = "stays"
       THEN /\ credits' = "have" /\ held' = FALSE /\ reset' = "none" /\ given' = "none" /\ outOn' = "none"
            /\ blockedOn' = "none" /\ waits' = FALSE /\ UNCHANGED bubbles
       ELSE Cleared
    /\ Learn(account, "have", "none")
    /\ watch' = "none" /\ shownOn' = "none"
    /\ UNCHANGED <<said, sent, account, flying, asking, due>>
    /\ UNCHANGED modelVars

\* The turn is answered with no error: the credits are back, and the bubble goes, and a stated wait is over. "stays":
\* the window before it kept the bubble. The account has credits, whatever was known, and the watch is over.
AnsweredWith(mode) ==
    /\ open /\ open' = FALSE
    /\ IF mode = "stays"
       THEN /\ credits' = "have" /\ held' = FALSE /\ reset' = "none" /\ given' = "none" /\ outOn' = "none"
            /\ blockedOn' = "none" /\ waits' = FALSE /\ UNCHANGED bubbles
       ELSE Cleared
    /\ Learn(account, "have", "none")
    /\ watch' = "none" /\ shownOn' = "none"
    /\ UNCHANGED <<errored, said, sent, account, flying, asking, due>>
    /\ UNCHANGED modelVars

\* The turn ends in an error that is not a usage limit: red after it; the credits are as they were.
Error ==
    /\ open /\ open' = FALSE /\ errored' = TRUE
    /\ UNCHANGED <<credits, held, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits, due>>
    /\ UNCHANGED hubVars
    /\ UNCHANGED modelVars

\* The turn ends in a rate limit or an overload, after the harness's own retries: red after it, as an error, and no
\* retry (Supervisor.tla NoRecoveryForThrottle). The provider's stated wait, when it gave one still ahead, holds what
\* the person did not ask for (Credits::throttled); the later of two stated waits stands. Nothing shows of it but the
\* red: no bubble, nothing said.
Throttle ==
    /\ open /\ open' = FALSE /\ errored' = TRUE
    /\ waits' \in {waits, TRUE}
    /\ UNCHANGED <<credits, held, bubbles, said, sent, reset, given, account, outOn, blockedOn, due>>
    /\ UNCHANGED hubVars
    /\ UNCHANGED modelVars

\* The person stops the turn: it ends with nothing answered, the credits as they were.
Stop ==
    /\ open /\ open' = FALSE
    /\ UNCHANGED <<credits, held, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits, due>>
    /\ UNCHANGED hubVars
    /\ UNCHANGED modelVars

\* The turn reaches the usage limit of the session's account and no account can take the work: out of credits on that
\* account, one bubble, and nothing said in the transcript (the limit's error is a Broken message, the rotation's
\* notice is the log's). The report gives a reset time ahead or already past, or none (r); with none, the time known
\* since the account ran out stays (ResetKept), and held is whether the kept time is ahead. Work the rotation was to
\* hand on may leave starting held on that account (rotationExhausted). "stack": a bubble per limit; "said": the
\* limit told in the transcript while out; "lost": a report with no time writes "none" over the known time. The hub
\* learns the same of the account (a time already past is none to it), and the supervisor's bubble is the one bubble:
\* one drawn from an answer goes, with the watch.
OutOnAccount(mode) ==
    /\ open /\ open' = FALSE /\ errored' = FALSE /\ credits' = "out" /\ outOn' = account
    /\ \E r \in Resets :
        /\ given' = IF r = "none" THEN (IF credits = "out" THEN given ELSE "none") ELSE r
        /\ reset' = IF r = "none" /\ mode # "lost" THEN (IF credits = "out" THEN reset ELSE "none") ELSE r
        /\ Learn(account, "out", r)
    /\ held' = (reset' = "ahead")
    /\ blockedOn' \in {blockedOn, account}
    /\ bubbles' = IF mode = "stack" THEN bubbles + 1 ELSE 1
    /\ said' = IF mode = "said" /\ credits = "out" THEN said + 1 ELSE said
    /\ watch' = "none" /\ shownOn' = "none"
    /\ UNCHANGED <<sent, account, flying, asking, waits, due>>

LimitWith(mode) == OutOnAccount(mode) /\ UNCHANGED modelVars

\* The turn reaches Fable's own limit on the Claude account, its other models' credits left: the model's limit, never
\* the account's. The interrupted work waits on a choice of model (pending), red as a break; nothing of the account's
\* credits changes: no bubble, no hold, no answer that it is out, no rotation. "modelout": the server before it, which
\* read the limit as the account's usage limit (the driver's "out of usage credits") and marked the account out, as
\* LimitWith does.
ModelLimitWith(mode) ==
    /\ open /\ model = "fable" /\ account = "first"
    /\ IF mode = "modelout"
       THEN /\ OutOnAccount(mode)
            /\ modelOut' = modelOut + 1
            /\ UNCHANGED <<model, pending>>
       ELSE /\ open' = FALSE /\ errored' = TRUE /\ pending' = TRUE
            /\ UNCHANGED <<credits, held, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits, due>>
            /\ UNCHANGED hubVars
            /\ UNCHANGED <<model, modelOut>>

\* The server's switch (Hub::switchModelAfterLimit, the policy's switch_model_after_limit): the session goes to Opus on
\* the same account and the interrupted work goes on there at once. Nothing of the account's credits changes.
AutoSwitch ==
    /\ pending /\ model = "fable"
    /\ model' = "opus" /\ pending' = FALSE /\ open' = TRUE /\ errored' = FALSE
    /\ Opens
    /\ UNCHANGED <<credits, held, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits>>
    /\ due' \in {due, FALSE}
    /\ UNCHANGED <<known, kreset, fresh, shownOn, flying, asking, modelOut>>

\* The person's /model to the other model while no turn runs. Held by a model limit, it is their choice of model: the
\* hold ends and the work goes on on the new model at once. "modelkept": the server before it, which kept the hold
\* (it refused the /model, or left the work waiting on the old model's choice).
SwitchModelWith(mode) ==
    /\ ~open
    /\ model' \in Models \ {model}
    /\ IF pending /\ mode # "modelkept"
       THEN /\ pending' = FALSE /\ open' = TRUE /\ errored' = FALSE /\ Opens
       ELSE UNCHANGED <<pending, open, errored, watch>>
    /\ UNCHANGED <<credits, held, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits>>
    /\ due' \in {due, FALSE}
    /\ UNCHANGED <<known, kreset, fresh, shownOn, flying, asking, modelOut>>

\* The person stops the work a model limit holds: the hold ends, nothing goes on (Supervisor::stop, clearContinuation).
\* The red the hold alone carried (after a restart, when the limit's error is gone) goes with it: stopped, nothing
\* pending, is grey; the limit's own error, still held, stays red.
StopHeld ==
    /\ pending /\ ~open /\ pending' = FALSE /\ errored' \in {errored, FALSE}
    /\ UNCHANGED <<credits, held, open, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits, due>>
    /\ UNCHANGED hubVars
    /\ UNCHANGED <<model, modelOut>>

\* The session's account changes while no turn runs (the person's /account, or the server's rotation): the credits that
\* ran out were the old account's, so they go, with the bubble, its reset time and both holds; the red of the limit's
\* error goes, an error that breaks the session stays (either may be the last). Nothing opens a turn. "kept": the
\* server before it, which left all of it on the new account.
\*
\* The person's switch is an ask for the new account's credits: the session watches it. A fresh answer is used at
\* once: "out" draws the bubble for the new account in this step, "have" draws none. With none fresh, a lookup starts
\* when the account has one and the rule lets it (or none does: the check then ends with nothing claimed), and nothing
\* is drawn while it runs. An account with no lookup has only what its own turns said: "out" until a reset time still
\* ahead is used past the reuse time too, and draws the bubble. "blind": the server before the check, which drew
\* nothing. The server's own switch asks nothing and watches nothing, and never moves to an account known to be out
\* until a reset time still ahead.
SwitchWith(mode) ==
    /\ ~open /\ ~pending
    /\ \E a \in Accounts \ {account}, person \in BOOLEAN :
        /\ account' = a
        /\ IF person
           THEN /\ watch' = a
                /\ IF a \in fresh
                   THEN /\ shownOn' = IF known[a] = "out" /\ mode # "blind" THEN a ELSE "none"
                        /\ UNCHANGED <<flying, asking>>
                   ELSE \/ /\ shownOn' = "none"
                           /\ flying' \in {flying, flying \cup {a}}
                           /\ UNCHANGED asking
                        \/ /\ known[a] = "out" /\ kreset[a] = "ahead" /\ mode # "blind"
                           /\ shownOn' = a
                           /\ UNCHANGED <<flying, asking>>
           ELSE /\ ~(known[a] = "out" /\ kreset[a] = "ahead")
                /\ watch' = "none" /\ shownOn' = "none"
                /\ UNCHANGED <<flying, asking>>
    /\ IF mode = "kept"
       THEN UNCHANGED <<credits, held, bubbles, reset, given, outOn, blockedOn, errored, waits>>
       ELSE /\ Cleared
            /\ errored' \in IF credits = "out" THEN {errored, FALSE} ELSE {errored}
    /\ due' \in {due, FALSE}
    /\ UNCHANGED <<open, said, sent, known, kreset, fresh>>
    /\ UNCHANGED modelVars

\* The person asks for the account's usage (/usage): a lookup of it starts, when the rule lets it, or one runs already.
\* With no reading to show, the answer waits for that lookup (asking: Hub::pendingUsage_), never a line that says to
\* ask again (Glenn, 2026-12-07: "that's also not OK"); with one, it is answered at once. Nothing waits on it: no
\* action of the session's turns reads asking (Glenn, 2026-12-07: "as long as it doesn't block me").
Usage ==
    /\ flying' = flying \cup {account}
    /\ asking' \in {asking, asking \cup {account}}
    /\ UNCHANGED supVars
    /\ UNCHANGED <<known, kreset, fresh, watch, shownOn>>
    /\ UNCHANGED modelVars

\* The lookup of `a` ends. Unknown (it failed, could not start, or says neither): nothing is claimed and nothing drawn
\* changes. "have": the account has credits, and a bubble drawn for it goes. "out", with the reset time when the
\* provider gave one: the session that watches `a` (it is on `a`: WatchIsAccount) draws the bubble; a session that
\* left `a` draws nothing of it. "stale": the result painted whatever the session was on by then. "unknownpaints": a
\* failed lookup painted the bubble. "blind": the server before the check.
ResultWith(a, mode) ==
    /\ a \in flying /\ flying' = flying \ {a}
    \* Each /usage waiting on it is answered now (Hub::answerPendingUsage). "unanswered": the hub that forgot them.
    /\ asking' = IF mode = "unanswered" THEN asking ELSE asking \ {a}
    /\ \E v \in Verdicts, r \in {"none", "ahead"} :
        IF v = "unknown"
        THEN /\ shownOn' = IF mode = "unknownpaints" /\ watch = a THEN a ELSE shownOn
             /\ UNCHANGED <<known, kreset, fresh>>
             /\ UNCHANGED supVars
        ELSE /\ Learn(a, v, r)
             /\ shownOn' = IF v = "have" THEN (IF shownOn = a THEN "none" ELSE shownOn)
                           ELSE IF mode = "blind" THEN shownOn
                           ELSE IF watch = a \/ mode = "stale" THEN a
                           ELSE shownOn
             /\ IF v = "have" /\ a = account /\ credits = "out" /\ mode # "blind"
                THEN /\ credits' = "have" /\ held' = FALSE /\ bubbles' = 0 /\ reset' = "none" /\ given' = "none"
                     /\ outOn' = "none" /\ blockedOn' = "none"
                     /\ open' \in IF ~open /\ ~pending /\ ~waits THEN {FALSE, TRUE} ELSE {open}
                     /\ due' \in IF open' /\ ~open THEN {due, FALSE} ELSE {due}
                     /\ UNCHANGED <<errored, said, sent, account, waits>>
                ELSE UNCHANGED supVars
    /\ watch' = IF (open \/ open') /\ shownOn' = "none" THEN "none" ELSE watch
    /\ UNCHANGED modelVars

\* The server restarts: what it held in memory is gone, the error with it, a stated wait, and all the hub knew, watched,
\* drew from an answer or had in flight. The model and a model limit's hold are durable (the store): they stay, and the
\* work held stays red. Out with a reset time still ahead stays too (the credits book, src/server/credits_book.h;
\* Supervisor's Config::outAtStart): out, held, its bubble, its reset time and its account, and starting held, so that
\* nothing the person did not ask for goes to the account before that time (Studio, 2026-12-03: emma's account, out
\* for days, was started at once after a restart, and that start, with no network yet, read as a lost login).
\* "forget": the server before it, which kept the credits in memory only, so a restart ended the hold.
RestartWith(mode) ==
    /\ open' = FALSE /\ errored' = pending
    /\ IF held /\ mode # "forget"
       THEN /\ blockedOn' = account /\ waits' = FALSE
            /\ UNCHANGED <<credits, held, bubbles, reset, given, outOn>>
       ELSE Cleared
    /\ known' = [a \in Accounts |-> "unknown"] /\ kreset' = [a \in Accounts |-> "none"] /\ fresh' = {}
    /\ watch' = "none" /\ shownOn' = "none" /\ flying' = {} /\ asking' = {}
    /\ due' \in {due, FALSE}
    /\ UNCHANGED <<said, sent, account>>
    /\ UNCHANGED modelVars
Restart == RestartWith("fixed")

\* Once the supervisor's limit hold has passed its reset time, tick() lifts blockedOn even if no turn waits to open.
LiftCreditHold ==
    /\ ~held /\ blockedOn # "none" /\ blockedOn' = "none"
    /\ UNCHANGED <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, waits, due>>
    /\ UNCHANGED hubVars
    /\ UNCHANGED modelVars

OldNextWith(mode) ==
    Prompt \/ ServerTurnWith(mode) \/ Arrive \/ (mode # "stuck" /\ Queue) \/ TimeWith(mode) \/ ProgressWith(mode) \/ AnsweredWith(mode) \/
    Error \/ Throttle \/ Stop \/ LimitWith(mode) \/ LiftCreditHold \/ SwitchWith(mode) \/ Usage \/ (\E a \in Accounts : ResultWith(a, mode)) \/ RestartWith(mode) \/
    ModelLimitWith(mode) \/ AutoSwitch \/ SwitchModelWith(mode) \/ StopHeld

NextWith(mode) == (OldNextWith(mode) /\ MailKept) \/ MailWith(mode) \/ MailTurnWith(mode)

Spec == Init /\ [][NextWith("fixed")]_vars

\* Every lookup in flight ends (the server answers every account it took: Server::refreshSubscriptionUsage).
LiveSpec == Spec /\ \A a \in Accounts : WF_vars(ResultWith(a, "fixed") /\ MailKept)

\* What was kept goes once nothing holds. Time goes on (a stated wait and a reset time each pass), a turn that runs
\* ends, and the server sends what it kept whenever nothing holds it (Supervisor::tick for a kept wake, the bus's retry
\* for a message left in its inbox). "stuck": the server that kept it and never sent it.
\* Time going on, written out as the one TimeWith step that passes the stated wait, or the reset time, alone (cheap
\* for TLC to find enabled, as a TimeWith of every subset is not). Unwatch changes nothing here: open with no bubble
\* drawn already watches nothing (WatchingTurnShows).
WaitPasses ==
    /\ waits /\ waits' = FALSE
    /\ UNCHANGED <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn, due>>
    /\ UNCHANGED hubVars
    /\ UNCHANGED modelVars
ResetPasses ==
    /\ held /\ held' = FALSE /\ reset' = "past" /\ given' = IF given = reset THEN "past" ELSE given
    /\ UNCHANGED <<credits, open, errored, bubbles, said, sent, account, outOn, blockedOn, waits, due>>
    /\ UNCHANGED hubVars
    /\ UNCHANGED modelVars

WaitLiveSpec ==
    /\ Spec
    /\ WF_vars(WaitPasses /\ MailKept)
    /\ WF_vars(ResetPasses /\ MailKept)
    /\ WF_vars(Error /\ MailKept)
    /\ SF_vars((DeliverWith("fixed") \/ Queue) /\ MailKept)

\* ---- Properties ----

\* One bubble, never stacked.
OneBubble == bubbles <= 1

\* The bubble shows exactly while the AI is out of credits: it goes when they are back.
BubbleOnlyWhileOut == (bubbles > 0) <=> (credits = "out")

\* Nothing about credits is added to the transcript while out.
NothingSaidWhileOut == said = 0

\* Held only while out: a bubble drawn from an answer holds nothing.
HeldOnlyWhileOut == held => credits = "out"

\* Before the reset time the harness gave, or the wait the provider stated with a rate limit, no turn opens on the
\* account that the person did not type.
NothingSentWhileHeld == sent = 0

\* While out, another AI's message neither goes into the turn that checks the account nor opens one, but the one check
\* a reset time that came allows (MailWith, MailTurnWith; Supervisor::mailWaitsOut).
MailWaitsOut == mailed = 0

\* That check is used only while out and not held.
CheckedOnlyWhileOut == checked => credits = "out" /\ ~held

\* The reset time, once the harness gave it, stays with the bubble until the credits are back or the account changes;
\* a newer one replaces it.
ResetKept == credits = "out" => reset = given

\* While the newest reset time the harness gave has not come, the account is held.
HeldWhileAhead == credits = "out" /\ given = "ahead" => held

\* The bubble names the account that ran out, and that is the session's account: out on no other.
AccountNamed == (credits = "out" => outOn = account) /\ (credits = "have" => outOn = "none")

\* Starting is held only by a limit of the session's own account, while out: never on an account switched to.
BlockedOnlyByItsAccount == blockedOn \in {"none", account} /\ (blockedOn # "none" => credits = "out")

\* At rest while out, the red pip under the red bubble (Glenn, 2026-12-12: "I expect to see nothing but a blue pip for
\* a short moment, and the return to red pip."). While a turn runs (`open`), the bubble hides and the blue working
\* strip pulses (TryingIsBlue): the check, and back to red when it finds the account still out.
RedWhileOut == ShowsOut => Look = "red"
TryingIsBlueWith(mode) == open => LookWith(mode) = "pulse" /\ ~ShowsOutWith(mode)
TryingIsBlue == TryingIsBlueWith("fixed")

\* Red is for a break (Glenn, 2026-11-30: "red prompt is just a convenient way to signal ai is broken somehow"): a
\* turn that ended in an error besides the limit is red, out of credits or not.
RedWhenBroken == errored /\ ~open => Look = "red"

LookTyped == Look \in Looks

\* The session watches only the account it is on.
WatchIsAccount == watch \in {"none", account}

\* The bubble drawn from an answer is the session's current account's, always: no bubble from a result for another
\* account, and none of the account just left over the new one.
BubbleOnItsAccount == shownOn \in {"none", account}

\* It is drawn only for the account the session watches (a person switched it there).
ShownOnlyWatched == shownOn # "none" => watch = shownOn

\* While a turn runs, the session watches an account only with its bubble shown: an answer never paints over work
\* that runs.
WatchingTurnShows == open /\ watch # "none" => shownOn = watch

\* It is drawn only from an "out" answer that stands: Unknown never shows the bubble, and a session on an account
\* known to have credits is never shown out.
ShownIsKnownOut == shownOn # "none" => known[shownOn] = "out"
NeverOutWithCredits == known[account] = "have" => shownOn = "none" /\ credits = "have"

\* No bubble for an account whose reset time has passed, and no "out" answer kept past it: it is used again only
\* while its reset time is ahead.
NoBubblePastReset == shownOn # "none" => kreset[shownOn] # "past"
NoReusePastReset == \A a \in Accounts : known[a] = "out" => kreset[a] # "past"

\* The session a person switched to an account known, fresh, to be out shows the bubble: at once, with no prompt sent
\* to reach the limit first.
FreshOutIsShown == watch = account /\ account \in fresh /\ known[account] = "out" => shownOn = account

\* One bubble in all: the supervisor's own, or the one drawn from an answer, never both.
OneBubbleInAll == ~(credits = "out" /\ shownOn # "none")

\* Only an answer that claims something is fresh.
FreshIsKnown == \A a \in fresh : known[a] # "unknown"

\* A /usage waits only on a lookup in flight: the end of each lookup answers every /usage waiting on it.
AnswerWaitsOnLookup == asking \subseteq flying

\* Every /usage waiting is answered.
UsageAnswered == \A a \in Accounts : (a \in asking) ~> (a \notin asking)

\* A check ends: every lookup in flight is answered.
CheckEnds == \A a \in Accounts : (a \in flying) ~> (a \notin flying)

\* A model's own limit never marks the account out of credits: no bubble, no hold, no rotation from it.
NoAccountOutForModel == modelOut = 0

\* A model limit holds only the model whose limit it was: once the session is on another model, nothing holds the work.
HoldOnItsModel == pending => model = "fable"

\* Work held by a model limit runs no turn.
HeldRunsNothing == pending => ~open

\* What came during a stated wait goes once it passes: it is sent, or taken into a turn the person opened, or a
\* restart dropped it (a wake; a bus message stays in its inbox and goes), unless by then the account is out of credits
\* with a reset time ahead (held, whose own reset time it then waits for) or the work waits on the person's choice of
\* model. Without the escape for held, a person who reaches the usage limit again before each reset keeps it held for
\* ever: the person's turns, not the stated wait.
HeldDeliversAfterWait == due ~> (~due \/ held \/ pending)

\* The stated wait's liveness on a smaller instance (OutOfCreditsWaitLive.cfg, under its time cap): no lookup in flight
\* and no model limit, parts the wait never touches and whose own properties the full spec checks.
WaitInstance == flying = {} /\ ~pending

\* CheckEnds on the instance it had before the stated wait and other AIs' messages (OutOfCreditsLive.cfg): lookups
\* never touch either.
NoWait == ~waits /\ ~due /\ mailed = 0 /\ ~checked

\* Bounds for TLC: the counters stop where a broken mode has already shown itself.
\* The hold ends only when its reset time comes, a turn runs, a lookup proves the account has credits, or the account
\* changes: never by a restart (the credits book).
HoldOutlivesRestart == [][held /\ ~held' => reset' = "past" \/ open \/ account' # account \/ known'[account] = "have"]_vars

Bounded == bubbles <= 3 /\ said <= 3 /\ sent <= 3 /\ modelOut <= 3 /\ mailed <= 3

=============================================================================
