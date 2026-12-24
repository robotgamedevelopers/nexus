----------------------------- MODULE WindowLogin -----------------------------
(***************************************************************************)
(* The window's account state for one conversation (src/frame_host.cpp:    *)
(* startLogin, settleLogin, activateSignIn, switchAccount, setAccount, and *)
(* pollLink's handling of each state, a lost link and a cut action;        *)
(* docs/accounts.md "Switching accounts"), against the server it shows.   *)
(* The server is the authority: the conversation's account, which accounts *)
(* need signing in, and each account's sign-in flow (none, offered to any  *)
(* window, held by this window, or by another) are its; the window holds   *)
(* only what it has asked for and not yet seen answered:                   *)
(*   login   the sign-in the person started in this tab (/login, /account,  *)
(*           a pick in the card): its account, the account it switches     *)
(*           from once signed in ("-": none, a /login), its claim's action *)
(*           number (0: it reopened a flow this window held already) and  *)
(*           that flow's id                                                *)
(*   claim   each account's claim this window sent: the flow it names and  *)
(*           its action number                                             *)
(*   owned   the accounts this tab claimed (LinkSignIn::claimSessions)     *)
(*   sel     the action number of the account switch it waits for, 0 none *)
(*   picked  the target of an explicit saved-account switch, watched for  *)
(*           a sign-in request until a new choice or link loss. The walk  *)
(*           has no AI/tool replies, which would also end the watch.      *)
(* Each state the server sends is taken whole (React): a switch the server *)
(* applied is no longer waited for, a claim refused or whose flow went is  *)
(* dropped, and the pending sign-in settles: signed in, it switches the    *)
(* conversation if the person picked the account and it is still on the   *)
(* one it was on (once: never while another switch is in flight); failed, *)
(* it ends. The window's actions go in order; the server applies them one  *)
(* at a time (Apply). A lost link (Lost) drops everything the window held  *)
(* but the switch it waits for, the server lets go of the flows it held,   *)
(* and the actions not yet applied are either sent again once it is back   *)
(* (a link that redials: mosh) or cut (the native window's relay in WSL2:  *)
(* LinkState::cut), never both. A restarted window is a lost link whose   *)
(* window comes back with nothing held at all.                             *)
(*                                                                         *)
(* Properties (the owner's rules: the window never shows a conversation on *)
(* an account it is not on, nor a sign-in needed or not against the        *)
(* server's word once the link is settled; a sign-in or switch completes   *)
(* once or is abandoned cleanly; a reconnected window converges):          *)
(*   SwitchOnTruth     every switch the window sends is to an account the  *)
(*                     server says is signed in, from the account the      *)
(*                     server says the conversation is on                  *)
(*   OneSwitchInFlight at most one switch is in flight, and it is the one  *)
(*                     the window waits for                                *)
(*   FlowLive          a pending sign-in rides a live flow: its claim not  *)
(*                     yet answered, or a flow this window holds           *)
(*   LostHoldsNothing  a lost link leaves no sign-in or claim pending       *)
(*   SelectionSettles  with the link up and every action answered or cut,  *)
(*                     the window waits for no switch                      *)
(*   PickSettles       after the switch is answered, only a switched,     *)
(*                     signed-in account can still be watched             *)
(*   ChoiceSwitches    a pick on the card of another account the server    *)
(*                     says is signed in sends the switch to it, unless    *)
(*                     one is in flight already                            *)
(*                                                                         *)
(* Fault names a reversed witness (models/witnesses/WLogin*.cfg):          *)
(*   "reopen"     the window before 2026-12-01: a sign-in that reopened a  *)
(*                flow it held did not note the flow, so when the flow     *)
(*                ended unsigned it stayed pending for good, and switched  *)
(*                the conversation whenever the account was later signed   *)
(*                in another way; FlowLive must fail                       *)
(*   "stuck-cut"  the window before 2026-12-01: a switch the relay cut was  *)
(*                waited for until some later action was applied, the      *)
(*                account menu and card hidden; SelectionSettles must fail *)
(*   "double"     an old login kept across a new switch, then settled      *)
(*                during it; OneSwitchInFlight must fail                  *)
(*   "unguarded"  only drop the settle guard in GuardSpec. A direct card  *)
(*                switch already overlaps the old sign-in there.          *)
(*   "blind"      a menu pick that does not check the account is signed    *)
(*                in; SwitchOnTruth must fail                              *)
(*   "keep"       a lost link that keeps the pending sign-in;              *)
(*                LostHoldsNothing must fail                               *)
(*   "ignore"     leave the deliberate choice pending after the server     *)
(*                reports that it needs signing in; PickSettles must fail *)
(*   "card-login" the window before 2026-12-04: every row of the card was  *)
(*                a sign-in alone, so a signed-in row sent nothing and a   *)
(*                conversation on a signed-out account could not be taken  *)
(*                back from the card; ChoiceSwitches must fail             *)
(*                                                                         *)
(* WindowLoginTrace.tla binds FrameHost to it: tests/window/               *)
(* window_login_walk.cpp.                                                  *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Accts, MaxAct, MaxFlow, Fault

NoLogin == [x |-> "", from |-> "-", act |-> 0, flow |-> 0]
NoClaim == [on |-> FALSE, flow |-> 0, act |-> 0]
NoFlow == [id |-> 0, by |-> "none"]
NoOut == [k |-> "", x |-> "", prev |-> "", f |-> 0, n |-> 0]
Bys == {"none", "open", "mine", "other"}

VARIABLES acct, need, offer, flows, queue, applied, link, sent,   \* the server and the link
          login, claim, owned, sel, picked, out, op                          \* the window, and the step's send
vars == <<acct, need, offer, flows, queue, applied, link, sent, login, claim, owned, sel, picked, out, op>>
server == <<acct, need, offer, flows>>
window == <<login, claim, owned, sel, picked>>

Init ==
    /\ acct \in Accts /\ need \in [Accts -> BOOLEAN] /\ flows = 0
    /\ offer = [x \in Accts |-> NoFlow] /\ queue = <<>> /\ applied = 0 /\ link = "up" /\ sent = 0
    /\ login = NoLogin /\ claim = [x \in Accts |-> NoClaim] /\ owned = {} /\ sel = 0 /\ picked = "" /\ out = NoOut /\ op = "init"

\* The window sends an action: numbered, after every other it sent.
Send(k, x, prev, f) ==
    /\ sent < MaxAct /\ sent' = sent + 1
    /\ out' = [k |-> k, x |-> x, prev |-> prev, f |-> f, n |-> sent + 1]
    /\ queue' = Append(queue, out')

----------------------------------------------------------------------------
\* The window takes the state the server sends (pollLink, then settleLogin): over the server's primed variables.
Claims1 == [x \in Accts |->
    LET c == claim[x]
        f == IF offer'[x].by # "none" /\ c.flow = 0 THEN offer'[x].id ELSE c.flow
        refused == c.act # 0 /\ applied' >= c.act /\ offer'[x].by \in {"none", "open"}
        gone == f # 0 /\ (offer'[x].by = "none" \/ offer'[x].id # f)
    IN IF ~c.on THEN c ELSE IF refused \/ gone THEN NoClaim ELSE [c EXCEPT !.flow = f]]
Sel1 == IF sel # 0 /\ applied' >= sel THEN 0 ELSE sel
\* The pending sign-in's flow has ended: its claim answered, or the flow it reopened gone or another window's.
Ended(x) == IF login.act # 0 THEN applied' >= login.act
            ELSE login.flow # 0 /\ ~(offer'[x].by = "mine" /\ offer'[x].id = login.flow)

\* startSessionLogin with a roster entry that needs signing in. It is called from a person's choice and from
\* settlePickedLogin on the new server snapshot, after claims and switch acknowledgements have been reconciled.
Enroll(x, from, f, c, o, l) ==
    IF f.by = "other" \/ c[x].on
    THEN /\ login' = l /\ claim' = c /\ owned' = o /\ UNCHANGED sent /\ out' = NoOut
    ELSE IF f.by = "mine"
         THEN /\ login' = [x |-> x, from |-> from, act |-> 0, flow |-> IF Fault = "reopen" THEN 0 ELSE f.id]
              /\ claim' = c /\ owned' = o /\ UNCHANGED sent /\ out' = NoOut
         ELSE /\ sent < MaxAct /\ sent' = sent + 1
              /\ out' = [k |-> "claim", x |-> x, prev |-> "", f |-> 0, n |-> sent + 1]
              /\ login' = [x |-> x, from |-> from, act |-> sent + 1, flow |-> 0]
              /\ claim' = [c EXCEPT ![x] = [on |-> TRUE, flow |-> 0, act |-> sent + 1]]
              /\ owned' = o \cup {x}

Settle ==
    IF login = NoLogin
    THEN /\ claim' = Claims1 /\ sel' = Sel1 /\ UNCHANGED <<login, owned, sent>> /\ out' = NoOut
    ELSE LET x == login.x IN
         IF ~need'[x] THEN
             /\ login' = NoLogin /\ claim' = Claims1 /\ UNCHANGED owned
             /\ IF login.from = acct' /\ x # acct' /\ (Sel1 = 0 \/ Fault \in {"double", "unguarded"}) /\ sent < MaxAct
                THEN /\ sent' = sent + 1 /\ sel' = sent + 1
                     /\ out' = [k |-> "set", x |-> x, prev |-> acct', f |-> 0, n |-> sent + 1]
                ELSE /\ sel' = Sel1 /\ out' = NoOut /\ UNCHANGED sent
         ELSE IF Ended(x) /\ offer'[x].by # "mine" THEN
             /\ login' = NoLogin /\ claim' = [Claims1 EXCEPT ![x] = NoClaim] /\ sel' = Sel1
             /\ out' = NoOut /\ UNCHANGED <<owned, sent>>
         ELSE /\ claim' = Claims1 /\ sel' = Sel1 /\ out' = NoOut /\ UNCHANGED <<login, owned, sent>>

\* The walk has one tab and no outside account switches. When the picked action is acknowledged the server is
\* either on its target or still on the previous account. A refusal needs a switch after enrollment. A later
\* sign-out on the new account needs only enrollment. A plain sign-out without a deliberate pick does neither.
React ==
    IF Fault # "ignore" /\ picked # "" /\ Sel1 = 0 /\ need'[picked]
    THEN /\ picked' = "" /\ sel' = Sel1
         /\ Enroll(picked, IF acct' = picked THEN "-" ELSE acct', offer'[picked], Claims1, owned, NoLogin)
    ELSE /\ UNCHANGED picked /\ Settle

\* The queue after React: the switch it sent, if any, goes last.
Queued(q) == IF out' # NoOut THEN Append(q, out') ELSE q

----------------------------------------------------------------------------
\* The server's steps, each sent to the window at once while the link is up.

\* The server applies the window's oldest action.
Apply ==
    /\ link = "up" /\ queue # <<>>
    /\ LET a == Head(queue) IN
       /\ applied' = a.n
       /\ IF a.k = "set" THEN
              /\ acct' = IF acct = a.prev /\ ~need[a.x] THEN a.x ELSE acct
              /\ UNCHANGED <<need, offer, flows>>
          ELSE LET ok == need[a.x] /\ (a.k = "claim" \/ (acct = a.x /\ (a.f = 0 \/ offer[a.x].id = a.f)))
                   minted == ok /\ offer[a.x].by = "none"
               IN /\ (minted => flows < MaxFlow)
                  /\ flows' = IF minted THEN flows + 1 ELSE flows
                  /\ offer' = IF ~ok THEN offer
                              ELSE [offer EXCEPT ![a.x] = IF minted THEN [id |-> flows + 1, by |-> "mine"]
                                                         ELSE IF @.by = "other" THEN @ ELSE [@ EXCEPT !.by = "mine"]]
                  /\ UNCHANGED <<acct, need>>
    /\ React /\ queue' = Queued(Tail(queue)) /\ UNCHANGED <<link>> /\ op' = "apply"

\* The person finished a sign-in in the browser (this window's flow, or another's), or the account was signed in
\* another way: it no longer needs signing in, and its flow is done.
SignedIn(x) ==
    /\ link = "up" /\ need[x] /\ offer[x].by \in {"mine", "other"}
    /\ need' = [need EXCEPT ![x] = FALSE] /\ offer' = [offer EXCEPT ![x] = NoFlow]
    /\ UNCHANGED <<acct, flows, applied, link>> /\ React /\ queue' = Queued(queue) /\ op' = "signedin"

\* A flow ends unsigned (the person never finished, declined, closed the page; its deadline; its process failed):
\* the server mints a fresh one, offered to any window.
FlowEnds(x) ==
    /\ link = "up" /\ offer[x].by # "none" /\ flows < MaxFlow
    /\ flows' = flows + 1 /\ offer' = [offer EXCEPT ![x] = [id |-> flows + 1, by |-> "open"]]
    /\ UNCHANGED <<acct, need, applied, link>> /\ React /\ queue' = Queued(queue) /\ op' = "flowends"

\* Another window claims a flow no window holds.
OtherTakes(x) ==
    /\ link = "up" /\ offer[x].by = "open"
    /\ offer' = [offer EXCEPT ![x].by = "other"]
    /\ UNCHANGED <<acct, need, flows, applied, link>> /\ React /\ queue' = Queued(queue) /\ op' = "othertakes"

\* The account is signed out (a /logout elsewhere, its login lost): it needs signing in, and a flow is offered.
SignOut(x) ==
    /\ link = "up" /\ ~need[x] /\ flows < MaxFlow
    /\ need' = [need EXCEPT ![x] = TRUE] /\ flows' = flows + 1
    /\ offer' = [offer EXCEPT ![x] = [id |-> flows + 1, by |-> "open"]]
    /\ UNCHANGED <<acct, applied, link>> /\ React /\ queue' = Queued(queue) /\ op' = "signout"

\* The link is lost. The window drops what it held but the switch it waits for; the server lets go of the window's
\* flows. The actions not yet applied are sent again when it is back (resend), or cut: the window is told which, and
\* stops waiting for a switch among them.
Lost(how) ==
    /\ link = "up" /\ link' = "down"
    /\ picked' = ""
    /\ login' = IF Fault = "keep" THEN login ELSE NoLogin
    /\ claim' = [x \in Accts |-> NoClaim] /\ owned' = {}
    /\ offer' = [x \in Accts |-> IF offer[x].by = "mine" THEN [offer[x] EXCEPT !.by = "open"] ELSE offer[x]]
    /\ IF how = "resend" THEN queue' = queue /\ sel' = sel
       ELSE /\ queue' = <<>>
            /\ sel' = IF Fault # "stuck-cut" /\ \E i \in DOMAIN queue : queue[i].n = sel THEN 0 ELSE sel
    /\ out' = NoOut /\ UNCHANGED <<acct, need, flows, applied, sent>> /\ op' = "lost-" \o how

\* The link is back (or the window restarted: then it holds nothing either, as after Lost): the state arrives whole.
Back ==
    /\ link = "down" /\ link' = "up"
    /\ UNCHANGED <<acct, need, offer, flows, applied>> /\ React /\ queue' = Queued(queue) /\ op' = "back"

----------------------------------------------------------------------------
\* The person's steps in the tab, on the state the window holds (the server's latest), link up.

\* /account (sl) or /login of account x: FrameHost::startLogin, the step named `name`.
StartAs(x, sl, name) ==
    /\ link = "up" /\ UNCHANGED <<acct, need, offer, flows, applied, link>>
    /\ op' = name
    /\ IF sl /\ sel # 0 THEN UNCHANGED <<window, queue, sent>> /\ out' = NoOut
       ELSE LET old == login.x
                \* The newest choice supersedes even a pending sign-in for another account. The double witness
                \* keeps that old sign-in when switching and lets its completion send a second switch.
                replaced == old # "" /\ old # x /\ (need[x] \/ Fault # "double")
                C1 == IF replaced /\ old \in owned THEN [claim EXCEPT ![old] = NoClaim] ELSE claim
                O1 == IF replaced /\ old \in owned THEN owned \ {old} ELSE owned
                L1 == IF replaced THEN NoLogin ELSE login
            IN IF ~need[x] THEN
                   /\ login' = L1 /\ claim' = C1 /\ owned' = O1
                   /\ IF sl /\ acct # x
                      THEN /\ Send("set", x, acct, 0) /\ sel' = sent + 1 /\ picked' = x
                      ELSE /\ picked' = "" /\ UNCHANGED <<sel, queue, sent>> /\ out' = NoOut
               ELSE /\ picked' = "" /\ UNCHANGED sel
                    /\ Enroll(x, IF sl THEN acct ELSE "-", offer[x], C1, O1, L1)
                    /\ queue' = Queued(queue)

Start(x, sl) == StartAs(x, sl, IF sl THEN "select" ELSE "login")

\* A pick on the sign-in card or the /account picker, a row or its Enter (FrameHost::accountAction "sign_in:",
\* chooseAccount): /account of x, but for the conversation's own account, which is its sign-in alone. Nothing while a
\* switch is in flight (FrameHost::previewAccounts offers no picker then).
Choose(x) ==
    IF sel # 0
    THEN /\ link = "up" /\ UNCHANGED <<server, applied, link, window, queue, sent>> /\ out' = NoOut
         /\ op' = "choose-" \o x
    ELSE StartAs(x, x # acct /\ Fault # "card-login", "choose-" \o x)

\* Enter on the sign-in card of the conversation's own account: FrameHost::activateSignIn.
Card ==
    /\ link = "up" /\ UNCHANGED <<acct, need, offer, flows, applied, link>> /\ op' = "card"
    /\ IF sel = 0 /\ (need[acct] \/ offer[acct].by # "none") /\ offer[acct].by \in {"none", "open"}
          /\ ~claim[acct].on
       THEN /\ Send("card", acct, "", offer[acct].id)
            /\ claim' = [claim EXCEPT ![acct] = [on |-> TRUE, flow |-> offer[acct].id, act |-> sent + 1]]
            /\ owned' = owned \cup {acct} /\ UNCHANGED <<login, sel, picked>>
       ELSE UNCHANGED <<window, queue, sent>> /\ out' = NoOut

\* The menu ignores a click on the current account. Other picks use startLogin too, including when the
\* account has come to need signing in since the menu opened.
Pick(x) ==
    IF acct = x
    THEN /\ link = "up" /\ UNCHANGED <<server, applied, link, window, queue, sent>> /\ out' = NoOut /\ op' = "pick"
    ELSE IF Fault = "blind" /\ need[x] /\ sel = 0
         THEN /\ link = "up" /\ UNCHANGED <<server, applied, link, login, claim, owned, picked>> /\ op' = "pick"
              /\ Send("set", x, acct, 0) /\ sel' = sent + 1
         ELSE StartAs(x, TRUE, "pick")

Next ==
    \/ Apply \/ Back \/ \E how \in {"resend", "cut"} : Lost(how)
    \/ \E x \in Accts : SignedIn(x) \/ FlowEnds(x) \/ OtherTakes(x) \/ SignOut(x) \/ Pick(x) \/ Choose(x)
                        \/ \E sl \in BOOLEAN : Start(x, sl)
    \/ Card

Spec == Init /\ [][Next]_vars

\* A three-account race outside the two-account walk. A direct "select:" on the card calls setAccount
\* without a previous-account condition and without startSessionLogin's replacement of the pending login.
\* Stop as soon as b signs in, before the server applies the switch to c. Only the settle guard keeps
\* b from sending a second switch. See directSwitchDuringLogin in tests/window/test_frame_host.cpp.
Direct(x) ==
    /\ link = "up" /\ sel = 0 /\ x # acct /\ ~need[x]
    /\ Send("set", x, "", 0) /\ sel' = sent + 1 /\ picked' = "" /\ op' = "direct"
    /\ UNCHANGED <<server, applied, link, login, claim, owned>>

GuardInit == Init /\ acct = "a" /\ need = [x \in Accts |-> x = "b"]
GuardNext ==
    \/ op = "init" /\ Start("b", TRUE)
    \/ op = "select" /\ Apply
    \/ op = "apply" /\ Direct("c")
    \/ op = "direct" /\ SignedIn("b")
    \/ op = "signedin" /\ UNCHANGED vars
GuardSpec == GuardInit /\ [][GuardNext]_vars
GuardSettled == op = "signedin" => login = NoLogin /\ sel = 2 /\ sent = 2 /\ out = NoOut

\* What TLC tells states apart by: every variable but op, the step's name. GuardSpec needs op and does not use View.
View == <<acct, need, offer, flows, queue, applied, link, sent, login, claim, owned, sel, picked, out>>

----------------------------------------------------------------------------
TypeOK ==
    /\ acct \in Accts /\ need \in [Accts -> BOOLEAN] /\ flows \in 0..MaxFlow
    /\ offer \in [Accts -> [id : 0..MaxFlow, by : Bys]] /\ applied \in 0..MaxAct /\ sent \in 0..MaxAct
    /\ link \in {"up", "down"} /\ sel \in 0..MaxAct /\ owned \subseteq Accts
    /\ picked \in Accts \cup {""}
    /\ login \in [x : Accts \cup {""}, from : Accts \cup {"-"}, act : 0..MaxAct, flow : 0..MaxFlow]
    /\ claim \in [Accts -> [on : BOOLEAN, flow : 0..MaxFlow, act : 0..MaxAct]]

SwitchOnTruth == out.k = "set" => ~need[out.x] /\ out.prev = acct /\ out.x # acct
OneSwitchInFlight == \A i \in DOMAIN queue : queue[i].k = "set" => queue[i].n = sel
FlowLive == login # NoLogin /\ need[login.x] => (login.act # 0 /\ applied < login.act) \/ offer[login.x].by = "mine"
LostHoldsNothing == link = "down" => login = NoLogin /\ picked = "" /\ \A x \in Accts : ~claim[x].on
SelectionSettles == link = "up" /\ queue = <<>> => sel = 0
PickSettles == picked # "" /\ sel = 0 => picked = acct /\ ~need[picked]
ChoiceSwitches == \A x \in Accts : op = "choose-" \o x /\ x # acct /\ ~need[x] => out.k = "set" \/ sel # 0
=============================================================================
