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
(* A provider's stated wait (the owner, 2026-11-30, the same words): a    *)
(* turn that ends in a rate limit or an overload (the driver's            *)
(* rate-limit, after the harness's own retries) with a time to come back  *)
(* holds the same until that time (waits), with no bubble and nothing    *)
(* said: only the person's own prompt goes. Nexus retries nothing on top *)
(* (Supervisor.tla NoRecoveryForThrottle).                               *)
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
(* an error. bubbles: the "Out of credits" bubbles the window shows. said: *)
(* transcript entries about credits added while out (the usage limit's     *)
(* error, the rotation's notice): none may be. sent: turns the person did  *)
(* not type opened while held: none may be. waits: a wait the provider    *)
(* stated with a rate limit is ahead.                                    *)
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
(*   WCreditsWaitSent  a wake or a bus message opened a turn before the   *)
(*                  provider's stated wait passed (the server before the  *)
(*                  wait was held): NothingSentWhileHeld rejects it.      *)
(***************************************************************************)
EXTENDS Naturals

Looks == {"grey", "pulse", "red", "redpulse"}
Accounts == {"first", "second"}
Resets == {"none", "ahead", "past"}

VARIABLES credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits

vars == <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits>>

TypeOK ==
    /\ credits \in {"have", "out"} /\ held \in BOOLEAN /\ open \in BOOLEAN /\ errored \in BOOLEAN
    /\ bubbles \in Nat /\ said \in Nat /\ sent \in Nat
    /\ reset \in Resets /\ given \in Resets /\ account \in Accounts /\ outOn \in Accounts \cup {"none"}
    /\ blockedOn \in Accounts \cup {"none"} /\ waits \in BOOLEAN

\* The look of the state cursor (sync::withCredits over cursorFrom, then cursorLook): a turn running while out is the
\* check, pulsing red; idle while out is red; otherwise as GreyCursor.tla draws it (busy pulses, an error is red, idle
\* is grey).
LookOf(c, o, e) ==
    IF c = "out" THEN (IF o THEN "redpulse" ELSE "red")
    ELSE IF o THEN "pulse"
    ELSE IF e THEN "red"
    ELSE "grey"
Look == LookOf(credits, open, errored)

\* Nothing of the credits: what the credits being back, a restart or a switch leaves. A wait the provider stated goes
\* with them: it was the old account's, or the turn after it was answered, or the server that held it in memory is gone.
Cleared ==
    /\ credits' = "have" /\ held' = FALSE /\ bubbles' = 0 /\ reset' = "none" /\ given' = "none" /\ outOn' = "none"
    /\ blockedOn' = "none" /\ waits' = FALSE

Init ==
    /\ credits = "have" /\ held = FALSE /\ open = FALSE /\ errored = FALSE /\ bubbles = 0 /\ said = 0 /\ sent = 0
    /\ reset = "none" /\ given = "none" /\ account \in Accounts /\ outOn = "none" /\ blockedOn = "none" /\ waits = FALSE

\* The person's own prompt opens a turn: while out, it is the check, held or not. It lifts the limit's hold on starting.
Prompt ==
    /\ ~open /\ open' = TRUE /\ errored' = FALSE /\ blockedOn' = "none"
    /\ UNCHANGED <<credits, held, bubbles, said, sent, reset, given, account, outOn, waits>>

\* A turn the person did not ask for opens (a wake, a bus message, a goal reminder, a recovery): only
\* while not held and no stated wait is ahead (Supervisor::creditsHeld). "sent": the server before the hold, which
\* opened it anyway while held; "waitsent": the server before the stated wait was held, which opened it while it was ahead.
ServerTurnWith(mode) ==
    /\ ~open /\ (~held \/ mode = "sent") /\ (~waits \/ mode = "waitsent")
    /\ open' = TRUE /\ errored' = FALSE /\ blockedOn' = "none"
    /\ sent' = IF held \/ waits THEN sent + 1 ELSE sent
    /\ UNCHANGED <<credits, held, bubbles, said, reset, given, account, outOn, waits>>

\* The reset time the harness gave comes: nothing is held any more (the credits are still out until a turn is answered).
\* A wait the provider stated may come at the same time.
ResetComes ==
    /\ held /\ held' = FALSE /\ reset' = "past"
    /\ given' = IF given = reset THEN "past" ELSE given
    /\ waits' \in {waits, FALSE}
    /\ UNCHANGED <<credits, open, errored, bubbles, said, sent, account, outOn, blockedOn>>

\* The wait the provider stated comes: what it held is held no more.
WaitComes ==
    /\ waits /\ waits' = FALSE
    /\ UNCHANGED <<credits, held, open, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn>>

\* The turn is answered with no error: the credits are back, and the bubble goes. "stays": the window before it kept
\* the bubble.
AnsweredWith(mode) ==
    /\ open /\ open' = FALSE
    /\ IF mode = "stays"
       THEN /\ credits' = "have" /\ held' = FALSE /\ reset' = "none" /\ given' = "none" /\ outOn' = "none"
            /\ blockedOn' = "none" /\ waits' = FALSE /\ UNCHANGED bubbles
       ELSE Cleared
    /\ UNCHANGED <<errored, said, sent, account>>

\* The turn ends in an error that is not a usage limit: red after it; the credits are as they were.
Error ==
    /\ open /\ open' = FALSE /\ errored' = TRUE
    /\ UNCHANGED <<credits, held, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits>>

\* The turn ends in a rate limit or an overload, after the harness's own retries: red after it, as an error; the
\* provider's stated wait, when it gave one still ahead, holds what the person did not ask for (Credits::throttled), and
\* nothing shows of it but the red: no bubble, nothing said.
Throttle ==
    /\ open /\ open' = FALSE /\ errored' = TRUE
    /\ waits' \in {waits, TRUE}
    /\ UNCHANGED <<credits, held, bubbles, said, sent, reset, given, account, outOn, blockedOn>>

\* The person stops the turn: it ends with nothing answered, the credits as they were.
Stop ==
    /\ open /\ open' = FALSE
    /\ UNCHANGED <<credits, held, errored, bubbles, said, sent, reset, given, account, outOn, blockedOn, waits>>

\* The turn reaches the usage limit of the session's account and no account can take the work: out of credits on that
\* account, one bubble, and nothing said in the transcript (the limit's error is a Broken message, the rotation's
\* notice is the log's). The report gives a reset time ahead or already past, or none (r); with none, the time known
\* since the account ran out stays (ResetKept), and held is whether the kept time is ahead. Work the rotation was to
\* hand on may leave starting held on that account (rotationExhausted). "stack": a bubble per limit; "said": the
\* limit told in the transcript while out; "lost": a report with no time writes "none" over the known time.
LimitWith(mode) ==
    /\ open /\ open' = FALSE /\ errored' = TRUE /\ credits' = "out" /\ outOn' = account
    /\ \E r \in Resets :
        /\ given' = IF r = "none" THEN (IF credits = "out" THEN given ELSE "none") ELSE r
        /\ reset' = IF r = "none" /\ mode # "lost" THEN (IF credits = "out" THEN reset ELSE "none") ELSE r
    /\ held' = (reset' = "ahead")
    /\ blockedOn' \in {blockedOn, account}
    /\ bubbles' = IF mode = "stack" THEN bubbles + 1 ELSE 1
    /\ said' = IF mode = "said" /\ credits = "out" THEN said + 1 ELSE said
    /\ UNCHANGED <<sent, account, waits>>

\* The session's account changes while no turn runs (the person's /select, or the server's rotation): the credits that
\* ran out were the old account's, so they go, with the bubble, its reset time and both holds; the red of the limit's
\* error goes, an error that breaks the session stays (either may be the last). Nothing opens a turn. "kept": the
\* server before it, which left all of it on the new account.
SwitchWith(mode) ==
    /\ ~open
    /\ \E a \in Accounts \ {account} : account' = a
    /\ IF mode = "kept"
       THEN UNCHANGED <<credits, held, bubbles, reset, given, outOn, blockedOn, errored, waits>>
       ELSE /\ Cleared
            /\ errored' \in IF credits = "out" THEN {errored, FALSE} ELSE {errored}
    /\ UNCHANGED <<open, said, sent>>

\* The server restarts: what it held in memory is gone, the credits, the holds and the error with it.
Restart ==
    /\ open' = FALSE /\ errored' = FALSE /\ Cleared
    /\ UNCHANGED <<said, sent, account>>

NextWith(mode) ==
    Prompt \/ ServerTurnWith(mode) \/ ResetComes \/ WaitComes \/ AnsweredWith(mode) \/ Error \/ Throttle \/ Stop \/
    LimitWith(mode) \/ SwitchWith(mode) \/ Restart

Spec == Init /\ [][NextWith("fixed")]_vars

\* ---- Properties ----

\* One bubble, never stacked.
OneBubble == bubbles <= 1

\* The bubble shows exactly while the AI is out of credits: it goes when they are back.
BubbleOnlyWhileOut == (bubbles > 0) <=> (credits = "out")

\* Nothing about credits is added to the transcript while out.
NothingSaidWhileOut == said = 0

\* Held only while out.
HeldOnlyWhileOut == held => credits = "out"

\* Before the reset time the harness gave, or the wait the provider stated, no turn opens on the account that the
\* person did not type.
NothingSentWhileHeld == sent = 0

\* The reset time, once the harness gave it, stays with the bubble until the credits are back or the account changes;
\* a newer one replaces it.
ResetKept == credits = "out" => reset = given

\* While the newest reset time the harness gave has not come, the account is held.
HeldWhileAhead == credits = "out" /\ given = "ahead" => held

\* The bubble names the account that ran out, and that is the session's account: out on no other.
AccountNamed == (credits = "out" => outOn = account) /\ (credits = "have" => outOn = "none")

\* Starting is held only by a limit of the session's own account, while out: never on an account switched to.
BlockedOnlyByItsAccount == blockedOn \in {"none", account} /\ (blockedOn # "none" => credits = "out")

\* While out: the check pulses red, and the cursor is red when it stops.
PulseWhileChecking == credits = "out" /\ open => Look = "redpulse"
RedWhileOut == credits = "out" /\ ~open => Look = "red"

LookTyped == Look \in Looks

\* Bounds for TLC: the counters stop where a broken mode has already shown itself.
Bounded == bubbles <= 3 /\ said <= 3 /\ sent <= 3

=============================================================================
