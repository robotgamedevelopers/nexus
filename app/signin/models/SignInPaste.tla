----------------------------- MODULE SignInPaste -----------------------------
(***************************************************************************)
(* Sign-in by a pasted code (docs/accounts.md "Sign in"; app/signin/signin.h *)
(* SignInDesk::codeWanted and SignInDesk::code): how an account whose      *)
(* vendor ends its browser sign-in on a page saying "paste this code into  *)
(* your application" (Antigravity's Google login) is signed in from any    *)
(* nexus window, on the server's machine or on another one (an iPad, an   *)
(* iPhone, a Mac over ssh), with the code passing only from the window     *)
(* that started the flow to the one process waiting for it, once.          *)
(*                                                                         *)
(* One account. The server marks it needed (a flow, its id durable and    *)
(* never reused). A window claims it (the person pressed Sign in in that   *)
(* tab): the first claim of a needed flow starts the account's enrollment *)
(* process; a claim of a running flow no window holds takes it over; any  *)
(* other claim is late. The process hands over the vendor's sign-in URL    *)
(* (url-sent), which the server offers to the holding window alone, and    *)
(* which that window opens in its own browser: nothing binds a port, so   *)
(* where the window runs does not matter. Once the vendor's CLI asks for   *)
(* the code, the process says so (asked), and the holding window alone is  *)
(* told; the person pastes the code into that window, which sends it up    *)
(* once. The server passes a code to the waiting process only when the    *)
(* flow is running, asked, not yet sent a code, and held by the very       *)
(* window that sent it; every other code is refused with a plain line and  *)
(* never reaches a process (Stray: any window may send anything, for any   *)
(* id, at any time). The process then enrolls (the account is signed in)  *)
(* or exits (the flow fails: a wrong code is not retried, the person       *)
(* starts again). A deadline ends any running flow. A window whose link    *)
(* ends lets go of what it held; a server restart drops every flow.        *)
(*                                                                         *)
(* Listens: the vendor's program also takes its own listener's redirect   *)
(* (Claude Code's `claude auth login`, which prints a page for a browser   *)
(* that cannot reach its listener and waits for that page's code beside    *)
(* the redirect). A window on the server's machine opens the URL and the   *)
(* browser's redirect reaches the listener, which the server replays from  *)
(* the holder's callback (Redirect); a window on another machine opens the *)
(* paste page and sends the code. One answer reaches the program: a code   *)
(* is refused once a redirect was replayed, and a redirect once a code     *)
(* went (ReplayCorrect, TakesCorrect; OneAnswerPerFlow). With Listens      *)
(* FALSE (Antigravity) no callback is ever taken.                          *)
(*                                                                         *)
(* Device: the vendor's CLI runs a device flow (Grok's and Muse's login): *)
(* its page shows a code the person enters on the vendor's own page, and  *)
(* the CLI finishes by itself once the person approves there (Approve).   *)
(* The process hands over that page (url-sent), which any holding window  *)
(* opens wherever it runs; the process never asks for a code, and no code *)
(* from any window ever reaches it (NoCodeToDevice). The witness           *)
(* WSignInPasteDeviceLocalOnly (the private page on the server's loopback,*)
(* as before) never signs a remote window's account in.                   *)
(*                                                                         *)
(* DeviceOff: the vendor's CLI runs a device flow only when the window    *)
(* that started the flow says it is off the server's machine (Codex:      *)
(* `codex login --device-auth`, the server's choice at the starting claim, *)
(* from the claim's flag, Off). A flow a window on the server's machine   *)
(* starts is the browser flow as before: the window opens the private page *)
(* and its browser reaches the CLI's own listener there (Browse); nothing *)
(* is ever asked or pasted, and no code reaches either kind. The flow is  *)
(* a device flow exactly when its starter was off the machine             *)
(* (DeviceOnlyOffMachine). The witness WSignInPasteCodexNoFlag (a server  *)
(* that ignores the flag, the browser flow always) never signs a remote   *)
(* window's account in; WSignInPasteCodexAlwaysOff (a window that always  *)
(* says it is off) breaks DeviceOnlyOffMachine.                           *)
(*                                                                         *)
(* Remote windows act exactly as local ones: the reachability check        *)
(* MCSignInPasteRemote.cfg (one window, on another machine) must find the  *)
(* account signed in (NeverSignedIn violated), and the reversed witness    *)
(* witnesses/WSignInPasteLocalOnly.tla (the page on the server's loopback, *)
(* as before) must not.                                                    *)
(***************************************************************************)
EXTENDS Integers, FiniteSets

CONSTANTS
    Clients,     \* the windows
    Remote,      \* those on another machine than the server
    Codes,       \* the codes a vendor page may show: opaque
    MaxFlows,    \* flow ids 1..MaxFlows
    MaxStrays,   \* how many hostile or stale codes the windows send in a behaviour
    MaxRestarts, \* how many times the server restarts
    Listens,     \* the vendor's program also takes its listener's redirect (Claude Code)
    Device,      \* the vendor's CLI runs a device flow: approved on the vendor's page, no code back (Grok, Muse)
    DeviceOff    \* a device flow only when its starting claim says off the server's machine, else the browser (Codex)

ASSUME Remote \subseteq Clients /\ MaxFlows >= 1 /\ MaxStrays >= 0 /\ MaxRestarts >= 0 /\ Listens \in BOOLEAN /\
       Device \in BOOLEAN /\ ~(Device /\ Listens) /\ DeviceOff \in BOOLEAN /\ ~(DeviceOff /\ (Device \/ Listens))

VARIABLES
    next,       \* the next flow id: durable
    flow,       \* each id's flow: state, opener (the window holding it), asked, sent
    proc,       \* the account's enrollment process: its state, the flow it serves, the code it was given
    conn,       \* which windows are linked
    view,       \* the offers each window last received
    claimed,    \* the offers each window has claimed
    opened,     \* the offers each window has opened in its browser
    pasted,     \* the flows each window has sent a code for from its dialog (never twice)
    up,         \* the windows' messages in flight, each delivered once
    strays,     \* how many stray codes were sent
    signedin,   \* the account is signed in
    restarts,
    sent,       \* ghost: how many codes reached each flow's process
    badfrom,    \* ghost: the flows a code reached from a window that did not hold the flow
    unasked,    \* ghost: the flows a code reached while their process was not asking
    answers,    \* ghost: how many answers (a code, a replayed redirect) reached each flow's process
    log         \* the lines the last step wrote to server.log

vars == <<next, flow, proc, conn, view, claimed, opened, pasted, up, strays, signedin, restarts, sent, badfrom, unasked,
          answers, log>>
win == <<conn, view, claimed, opened, pasted>>

None == "none"
Held == "held"
Ids == 1 .. MaxFlows
States == {"unused", "needed", "started", "url-sent", "waiting", "captured", "failed", "expired", "dropped"}
Live == {"needed", "started", "url-sent", "waiting"}
Running == {"started", "url-sent", "waiting"}
\* running: started, no URL yet; url: URL handed over; asking: the vendor's CLI waits for the code; got-code: it has one.
ProcStates == {"none", "running", "url", "asking", "got-code"}
\* What the listener got, in proc.code, when a redirect was replayed to it.
Redirected == "redirect"
\* What a device flow's process got once the person approved on the vendor's page.
Approved == "approved"
\* What a browser flow's process got once a browser on the server's machine reached its listener (DeviceOff).
Browsed == "browsed"
\* A claim's flag (its v): the window says it is off the server's machine (its browser cannot reach the loopback).
Off == "off"
NoProc == [st |-> "none", id |-> 0, code |-> None]
\* replayed: a redirect of the flow went to the program's listener (the code's callback-forwarded). device: its process
\* runs the vendor's device flow; starter: the window whose claim started it (None before).
NoFlow == [st |-> "unused", opener |-> None, asked |-> FALSE, sent |-> FALSE, replayed |-> FALSE, device |-> FALSE,
           starter |-> None]

\* What window c receives: each live flow, its holder (c, or held by a window it cannot name), whether its URL is there
\* and whether a code is wanted, both for the holder alone. Never a code.
PubFor(c) == {[id |-> i,
               opener |-> IF flow[i].opener = None THEN None ELSE IF flow[i].opener = c THEN c ELSE Held,
               url |-> (flow[i].st \in Running \ {"started"} /\ flow[i].opener = c),
               ask |-> (flow[i].st \in Running /\ flow[i].asked /\ ~flow[i].sent /\ flow[i].opener = c)] :
              i \in {j \in Ids : flow[j].st \in Live}}

Init ==
    /\ next = 1
    /\ flow = [i \in Ids |-> NoFlow]
    /\ proc = NoProc
    /\ conn = [c \in Clients |-> TRUE]
    /\ view = [c \in Clients |-> {}]
    /\ claimed = [c \in Clients |-> {}]
    /\ opened = [c \in Clients |-> {}]
    /\ pasted = [c \in Clients |-> {}]
    /\ up = {}
    /\ strays = 0
    /\ signedin = FALSE
    /\ restarts = 0
    /\ sent = [i \in Ids |-> 0]
    /\ badfrom = {}
    /\ unasked = {}
    /\ answers = [i \in Ids |-> 0]
    /\ log = {}

LiveIds == {i \in Ids : flow[i].st \in Live}
Ghosts == <<sent, badfrom, unasked, answers>>

----------------------------------------------------------------------------
\* The server.

Need ==
    /\ ~signedin /\ LiveIds = {} /\ next <= MaxFlows
    /\ flow' = [flow EXCEPT ![next] = [NoFlow EXCEPT !.st = "needed"]]
    /\ next' = next + 1
    /\ log' = {[id |-> next, event |-> "needed"]}
    /\ UNCHANGED <<proc, up, strays, signedin, restarts>> /\ UNCHANGED win /\ UNCHANGED Ghosts

\* Whether the server starts claim m's flow as a device flow (SignInDesk::claim): always for Grok and Muse; for Codex
\* only when the claim says it is off the server's machine.
DeviceCorrect(m) == Device \/ (DeviceOff /\ m.v = Off)

ClaimServed(D(_), m) ==
    LET i == m.id IN
    IF flow[i].st = "needed"
    THEN /\ flow' = [flow EXCEPT ![i].st = "started", ![i].opener = m.c, ![i].device = D(m), ![i].starter = m.c]
         /\ proc' = [st |-> "running", id |-> i, code |-> None]
         /\ log' = {[id |-> i, event |-> "started"]}
    ELSE IF flow[i].st \in Running /\ flow[i].opener = None
    THEN /\ flow' = [flow EXCEPT ![i].opener = m.c]
         /\ log' = {[id |-> i, event |-> "claimed"]}
         /\ UNCHANGED proc
    ELSE /\ log' = {[id |-> i, event |-> "late"]} /\ UNCHANGED <<flow, proc>>

OpenedCorrect(m) ==
    IF flow[m.id].st = "url-sent" /\ flow[m.id].opener = m.c
    THEN flow' = [flow EXCEPT ![m.id].st = "waiting"] /\ log' = {[id |-> m.id, event |-> "waiting"]}
    ELSE UNCHANGED flow /\ log' = {[id |-> m.id, event |-> "late"]}

\* Whether the server passes code message m on: the flow runs, its process asked, no code went yet, and the window
\* that sent it holds the flow (app/signin/signin.cpp SignInDesk::code).
TakesCorrect(m) ==
    LET i == m.id IN
    ~flow[i].device /\ ~DeviceOff /\ flow[i].st \in Running /\ flow[i].asked /\ ~flow[i].sent /\ ~flow[i].replayed /\ flow[i].opener = m.c

\* Whether the server replays callback message m to the program's listener (SignInDesk::callback): the program
\* listens, the flow waits (its URL opened), the window that sent it holds the flow, and no answer went yet.
ReplayCorrect(m) ==
    LET i == m.id IN
    Listens /\ flow[i].st = "waiting" /\ flow[i].opener = m.c /\ ~flow[i].sent /\ ~flow[i].replayed

\* A code message: passed to the waiting process once, or refused (a plain line to the window, in no effect the code).
\* T(m) is whether the server takes it; the ghosts record what a taken code broke, whatever T says.
CodeWith(T(_), m) ==
    LET i == m.id IN
    IF T(m)
    THEN /\ flow' = [flow EXCEPT ![i].sent = TRUE, ![i].asked = FALSE]
         /\ proc' = IF proc.id = i /\ proc.st = "asking" THEN [proc EXCEPT !.st = "got-code", !.code = m.v] ELSE proc
         /\ sent' = [sent EXCEPT ![i] = @ + 1]
         /\ badfrom' = IF flow[i].opener # m.c THEN badfrom \cup {i} ELSE badfrom
         /\ unasked' = IF ~(proc.id = i /\ proc.st = "asking") THEN unasked \cup {i} ELSE unasked
         /\ answers' = [answers EXCEPT ![i] = @ + 1]
         /\ log' = {[id |-> i, event |-> "code sent"]}
    ELSE /\ log' = {[id |-> i, event |-> "code refused"]}
         /\ UNCHANGED <<flow, proc, sent, badfrom, unasked, answers>>

\* A callback message: replayed to the listener once, or dropped. The listener takes what it is given, as the
\* program's paste prompt does: an answer to a process still running its sign-in.
CallbackWith(R(_), m) ==
    LET i == m.id IN
    IF R(m)
    THEN /\ flow' = [flow EXCEPT ![i].replayed = TRUE, ![i].asked = FALSE]
         /\ proc' = IF proc.id = i /\ proc.st \in {"url", "asking"} THEN [proc EXCEPT !.st = "got-code", !.code = Redirected]
                    ELSE proc
         /\ answers' = [answers EXCEPT ![i] = @ + 1]
         /\ log' = {[id |-> i, event |-> "forwarded"]}
         /\ UNCHANGED <<sent, badfrom, unasked>>
    ELSE /\ log' = {[id |-> i, event |-> "callback dropped"]}
         /\ UNCHANGED <<flow, proc, sent, badfrom, unasked, answers>>

ReceiveWith3(T(_), R(_), D(_), m) ==
    /\ m \in up
    /\ up' = up \ {m}
    /\ CASE m.kind = "claim"    -> ClaimServed(D, m) /\ UNCHANGED Ghosts
         [] m.kind = "opened"   -> OpenedCorrect(m) /\ UNCHANGED <<proc>> /\ UNCHANGED Ghosts
         [] m.kind = "code"     -> CodeWith(T, m)
         [] m.kind = "callback" -> CallbackWith(R, m)
    /\ UNCHANGED <<next, strays, signedin, restarts>> /\ UNCHANGED win

ReceiveWith2(T(_), R(_), m) == ReceiveWith3(T, R, DeviceCorrect, m)

ReceiveWith(T(_), m) == ReceiveWith2(T, ReplayCorrect, m)

Receive(m) == ReceiveWith(TakesCorrect, m)

\* The process hands the vendor's URL over (the enrollment helper's socket).
Url ==
    /\ proc.st = "running" /\ flow[proc.id].st = "started"
    /\ proc' = [proc EXCEPT !.st = "url"]
    /\ flow' = [flow EXCEPT ![proc.id].st = "url-sent"]
    /\ log' = {[id |-> proc.id, event |-> "url"]}
    /\ UNCHANGED <<next, up, strays, signedin, restarts>> /\ UNCHANGED win /\ UNCHANGED Ghosts

\* The vendor's CLI asks for the code; the process says so (SignInDesk::codeWanted).
Ask ==
    /\ proc.st = "url" /\ ~DeviceOff /\ ~flow[proc.id].device /\ flow[proc.id].st \in Running
    /\ proc' = [proc EXCEPT !.st = "asking"]
    /\ flow' = [flow EXCEPT ![proc.id].asked = TRUE]
    /\ log' = {[id |-> proc.id, event |-> "code asked"]}
    /\ UNCHANGED <<next, up, strays, signedin, restarts>> /\ UNCHANGED win /\ UNCHANGED Ghosts

\* A device flow: the person approves on the vendor's page a window opened (its code shown beside it), and the CLI's
\* poll finds the approval. No window sends anything: the page is the vendor's, wherever the window runs.
Approve ==
    /\ proc.st = "url" /\ flow[proc.id].device /\ flow[proc.id].st = "waiting"
    /\ \E c \in Clients : proc.id \in opened[c]
    /\ proc' = [proc EXCEPT !.st = "got-code", !.code = Approved]
    /\ log' = {[id |-> proc.id, event |-> "approved"]}
    /\ UNCHANGED <<next, flow, up, strays, signedin, restarts>> /\ UNCHANGED win /\ UNCHANGED Ghosts

\* A browser flow (DeviceOff, not a device flow): a window on the server's machine opened the private page, and its
\* browser reached the CLI's own listener there. A window on another machine never does: its browser cannot reach it.
Browse ==
    /\ DeviceOff /\ proc.st = "url" /\ ~flow[proc.id].device /\ flow[proc.id].st = "waiting"
    /\ \E c \in Clients \ Remote : proc.id \in opened[c]
    /\ proc' = [proc EXCEPT !.st = "got-code", !.code = Browsed]
    /\ log' = {[id |-> proc.id, event |-> "browsed"]}
    /\ UNCHANGED <<next, flow, up, strays, signedin, restarts>> /\ UNCHANGED win /\ UNCHANGED Ghosts

\* The vendor took the code: the enrollment is saved and the account signed in.
Enroll ==
    /\ proc.st = "got-code" /\ flow[proc.id].st \in Running
    /\ flow' = [flow EXCEPT ![proc.id].st = "captured", ![proc.id].opener = None]
    /\ signedin' = TRUE
    /\ proc' = NoProc
    /\ log' = {[id |-> proc.id, event |-> "captured"]}
    /\ UNCHANGED <<next, up, strays, restarts>> /\ UNCHANGED win /\ UNCHANGED Ghosts

\* The process ends with no enrollment (a wrong code, the person declined, the vendor failed): the flow fails.
Exit ==
    /\ proc.st # "none"
    /\ flow' = [flow EXCEPT ![proc.id].st = "failed", ![proc.id].opener = None]
    /\ proc' = NoProc
    /\ log' = {[id |-> proc.id, event |-> "failed"]}
    /\ UNCHANGED <<next, up, strays, signedin, restarts>> /\ UNCHANGED win /\ UNCHANGED Ghosts

\* A running flow's deadline passes: it expires and its process is ended.
Timeout(i) ==
    /\ flow[i].st \in Running
    /\ flow' = [flow EXCEPT ![i].st = "expired", ![i].opener = None]
    /\ proc' = IF proc.id = i THEN NoProc ELSE proc
    /\ log' = {[id |-> i, event |-> "expired"]}
    /\ UNCHANGED <<next, up, strays, signedin, restarts>> /\ UNCHANGED win /\ UNCHANGED Ghosts

Restart ==
    /\ restarts < MaxRestarts
    /\ restarts' = restarts + 1
    /\ flow' = [i \in Ids |-> IF flow[i].st \in Live THEN [flow[i] EXCEPT !.st = "dropped", !.opener = None]
                              ELSE flow[i]]
    /\ proc' = NoProc
    /\ log' = {[id |-> i, event |-> "dropped"] : i \in LiveIds}
    /\ UNCHANGED <<next, up, strays, signedin>> /\ UNCHANGED win /\ UNCHANGED Ghosts

----------------------------------------------------------------------------
\* The windows.

Quiet == log' = {}

Sync(c) ==
    /\ conn[c] /\ view[c] # PubFor(c) /\ view' = [view EXCEPT ![c] = PubFor(c)]
    /\ UNCHANGED <<conn, claimed, opened, pasted, up, strays>> /\ UNCHANGED <<next, flow, proc, signedin, restarts>>
    /\ UNCHANGED Ghosts /\ Quiet

\* The person presses Sign in in the tab: the window claims the flow no window holds, once. W(c) is whether window c
\* may claim (any window, here; only one on the server's machine in the old design, the witness's). O(c) is what its
\* claim says of where it is: off the server's machine exactly when it is (LinkSignIn's offMachine), here.
ClaimFrom(W(_), O(_), c) ==
    /\ conn[c] /\ W(c)
    /\ \E o \in view[c] :
        /\ o.opener = None /\ o.id \notin claimed[c]
        /\ up' = up \cup {[kind |-> "claim", id |-> o.id, c |-> c, v |-> IF O(c) THEN Off ELSE None]}
        /\ claimed' = [claimed EXCEPT ![c] = @ \cup {o.id}]
    /\ UNCHANGED <<conn, view, opened, pasted, strays>> /\ UNCHANGED <<next, flow, proc, signedin, restarts>>
    /\ UNCHANGED Ghosts /\ Quiet

SaysOff(c) == c \in Remote

ClaimWith(W(_), c) == ClaimFrom(W, SaysOff, c)

Claim(c) == ClaimWith(LAMBDA x : TRUE, c)

\* The window holding an offer with its URL opens it in its own browser, once: no gate, wherever the window is.
Open(c) ==
    /\ conn[c]
    /\ \E o \in view[c] :
        /\ o.opener = c /\ o.url /\ o.id \notin opened[c]
        /\ opened' = [opened EXCEPT ![c] = @ \cup {o.id}]
        /\ up' = up \cup {[kind |-> "opened", id |-> o.id, c |-> c, v |-> None]}
    /\ UNCHANGED <<conn, view, claimed, pasted, strays>> /\ UNCHANGED <<next, flow, proc, signedin, restarts>>
    /\ UNCHANGED Ghosts /\ Quiet

\* The person pastes the code the vendor's page showed into the dialog of the window that holds the flow, whose view
\* says a code is wanted; Enter sends it once and the dialog closes, wiped.
Paste(c, v) ==
    /\ conn[c]
    /\ \E o \in view[c] :
        /\ o.opener = c /\ o.ask /\ o.id \in opened[c] /\ o.id \notin pasted[c]
        /\ pasted' = [pasted EXCEPT ![c] = @ \cup {o.id}]
        /\ up' = up \cup {[kind |-> "code", id |-> o.id, c |-> c, v |-> v]}
    /\ UNCHANGED <<conn, view, claimed, opened, strays>> /\ UNCHANGED <<next, flow, proc, signedin, restarts>>
    /\ UNCHANGED Ghosts /\ Quiet

\* Anything else a window may send: a code for any flow, held by it or not, asked or not, once more or not (a resent
\* action, a stale view, a hostile peer on the link).
Stray(c, i, v) ==
    /\ conn[c] /\ strays < MaxStrays
    /\ strays' = strays + 1
    /\ up' = up \cup {[kind |-> "code", id |-> i, c |-> c, v |-> v]}
    /\ UNCHANGED <<conn, view, claimed, opened, pasted>> /\ UNCHANGED <<next, flow, proc, signedin, restarts>>
    /\ UNCHANGED Ghosts /\ Quiet

\* The browser of a window on the server's machine came back to the program's listener with the redirect, which the
\* holding window's own sign-in sends up as its callback (the walk's stand-in for the listener taking it directly).
\* A window on another machine never does: its browser cannot reach the server's loopback.
Redirect(c) ==
    /\ Listens /\ conn[c] /\ c \notin Remote
    /\ \E o \in view[c] :
        /\ o.opener = c /\ o.url /\ o.id \in opened[c]
        /\ [kind |-> "callback", id |-> o.id, c |-> c, v |-> None] \notin up
        /\ up' = up \cup {[kind |-> "callback", id |-> o.id, c |-> c, v |-> None]}
    /\ UNCHANGED <<conn, view, claimed, opened, pasted, strays>> /\ UNCHANGED <<next, flow, proc, signedin, restarts>>
    /\ UNCHANGED Ghosts /\ Quiet

\* A callback from any window for any flow (a hostile peer, a stale view).
StrayCallback(c, i) ==
    /\ Listens /\ conn[c] /\ strays < MaxStrays
    /\ strays' = strays + 1
    /\ up' = up \cup {[kind |-> "callback", id |-> i, c |-> c, v |-> None]}
    /\ UNCHANGED <<conn, view, claimed, opened, pasted>> /\ UNCHANGED <<next, flow, proc, signedin, restarts>>
    /\ UNCHANGED Ghosts /\ Quiet

\* A window's link ends: the server lets go of the flows it held.
Disconnect(c) ==
    /\ conn[c]
    /\ conn' = [conn EXCEPT ![c] = FALSE] /\ view' = [view EXCEPT ![c] = {}]
    /\ flow' = [i \in Ids |-> IF flow[i].opener = c THEN [flow[i] EXCEPT !.opener = None] ELSE flow[i]]
    /\ UNCHANGED <<claimed, opened, pasted, up, strays, next, proc, signedin, restarts>> /\ UNCHANGED Ghosts /\ Quiet

Connect(c) ==
    /\ ~conn[c] /\ conn' = [conn EXCEPT ![c] = TRUE]
    /\ UNCHANGED <<view, claimed, opened, pasted, up, strays, next, flow, proc, signedin, restarts>>
    /\ UNCHANGED Ghosts /\ Quiet

----------------------------------------------------------------------------

ServerNextWith3(T(_), R(_), D(_)) ==
    \/ Need \/ Url \/ Ask \/ Approve \/ Browse \/ Enroll \/ Exit \/ Restart
    \/ \E m \in up : ReceiveWith3(T, R, D, m)
    \/ \E i \in Ids : Timeout(i)

ServerNextWith2(T(_), R(_)) == ServerNextWith3(T, R, DeviceCorrect)

ServerNextWith(T(_)) == ServerNextWith2(T, ReplayCorrect)

WindowNextFrom(W(_), O(_)) ==
    \/ \E c \in Clients : Sync(c) \/ ClaimFrom(W, O, c) \/ Open(c) \/ Disconnect(c) \/ Connect(c) \/ Redirect(c)
    \/ \E c \in Clients, v \in Codes : Paste(c, v)
    \/ \E c \in Clients, i \in Ids, v \in Codes : Stray(c, i, v)
    \/ \E c \in Clients, i \in Ids : StrayCallback(c, i)

WindowNextWith(W(_)) == WindowNextFrom(W, SaysOff)

Next == ServerNextWith(TakesCorrect) \/ WindowNextWith(LAMBDA c : TRUE)

Fairness ==
    /\ \A i \in Ids : WF_vars(Timeout(i))
    /\ WF_vars(\E m \in up : Receive(m))
    /\ \A c \in Clients : WF_vars(Sync(c))

Spec == Init /\ [][Next]_vars /\ Fairness

----------------------------------------------------------------------------
\* Properties.

TypeOK ==
    /\ next \in 1 .. MaxFlows + 1
    /\ \A i \in Ids : flow[i].st \in States /\ flow[i].opener \in Clients \cup {None} /\
                      flow[i].asked \in BOOLEAN /\ flow[i].sent \in BOOLEAN /\ flow[i].replayed \in BOOLEAN /\
                      flow[i].device \in BOOLEAN /\ flow[i].starter \in Clients \cup {None}
    /\ proc.st \in ProcStates /\ proc.id \in 0 .. MaxFlows /\
       proc.code \in Codes \cup {None, Redirected, Approved, Browsed}
    /\ \A i \in Ids : answers[i] \in Nat
    /\ \A c \in Clients : claimed[c] \subseteq Ids /\ opened[c] \subseteq Ids /\ pasted[c] \subseteq Ids
    /\ strays \in 0 .. MaxStrays
    /\ signedin \in BOOLEAN
    /\ badfrom \subseteq Ids /\ unasked \subseteq Ids

\* At most one live flow.
OneFlow == Cardinality(LiveIds) <= 1
\* A process serves a running flow.
ProcessHasItsFlow == proc.st # "none" => flow[proc.id].st \in Running
\* One code, at most, ever reaches a flow's process: a second is refused.
OneCodePerFlow == \A i \in Ids : sent[i] <= 1
\* One answer, at most, reaches a flow's process: a code, or its listener's redirect, never both (Listens).
OneAnswerPerFlow == \A i \in Ids : answers[i] <= 1
\* No code from any window ever reaches a device flow's process: it asks for none (Grok, Muse).
NoCodeToDevice == \A i \in Ids : (flow[i].device \/ DeviceOff) => sent[i] = 0
\* A Codex flow runs the device flow exactly when the window that started it is off the server's machine: a window on
\* it keeps the browser flow, and one off it is never handed a page it cannot reach (DeviceOff).
DeviceOnlyOffMachine ==
    DeviceOff => \A i \in Ids : flow[i].starter # None => (flow[i].device <=> flow[i].starter \in Remote)
\* No redirect is ever replayed for a program that does not listen (Antigravity).
NoRedirectUnlessListens == ~Listens => \A i \in Ids : ~flow[i].replayed
\* A code reaches a flow's process only from the window holding that flow: never from another window.
CodeOnlyFromHolder == badfrom = {}
\* A code reaches a flow's process only while that process waits for one: never with no flow waiting.
CodeOnlyWhenAsked == unasked = {}
\* No code in server.log, and none in any window's state (the dialog's field and the action up are the window's own).
\* These two cannot fail: no action of this spec ever puts a code into log or view, so they hold by construction and
\* TLC checking them proves nothing. They state the rule; the real guard is in the code. The trace walk
\* (app/signin/tests/signin_paste_walk.cpp, clean()) scans every log line and every notice the real hub and desk write, on
\* every step of every walk, for each code's bytes, the URL and the tokens, and fails the walk on a hit; and the leak
\* scans in tests/server/signin_test.cpp (leaks()) do the same for the hub's log, its notices and the runner.
\*
\* What lies outside the binding (the walk drives the desk and the hub; these are bound by unit tests instead,
\* tests/server/signin_test.cpp unless named, each red when its bug is planted):
\*   - the runner's side of a code (sync::CodeHandoff, app/signin/signin.h): parsing "<id>-<nonce> ?code", a code before
\*     it is asked for, a second code, a wrong id, a code for an ending flow, partial writes, EAGAIN, EINTR and a gone
\*     terminal (paste_runner). The model's Deliver is one atomic step; the code's is a drained buffer, wiped after.
\*   - the server's rewrite of a window's token onto its link (sync::Hub::fromLink, called at src/server/server.cpp):
\*     a window can never act as another (paste_link). The model takes each action's client as given.
\*   - malformed codes. The model's Paste sends a well-formed code once; the window checks isSignInCode before it sends
\*     and never sends a malformed one, and when the server refuses a code (the flow still asked after the action was
\*     applied) the window lets the person paste again (tests/window/test_signin_host.cpp pastedCodeAnywhere). Each
\*     resend is one more Stray-shaped code here, which the server refuses unless the flow is asked and unsent.
\*   - a claim without pastes_code (no window of format 6 on sends one) is refused an Antigravity flow with a plain
\*     line (paste_hub). A server from before the pasted code is below every window's floor (sync/formats.h).
\*   - where the refusal's line is written: only into the session the window names, and only when that session is on
\*     the account the code is for: the live flow's account, or, once the flow is gone, the account the window's own
\*     action names (paste_hub). The model has no sessions.
NoCodeIn(r) == \A f \in DOMAIN r : r[f] \notin Codes
NoCodeInLog == \A r \in log : NoCodeIn(r)
NoCodeToWindows == \A c \in Clients : \A o \in view[c] : NoCodeIn(o)
\* Only a window holding the flow is ever told a code is wanted.
AskOnlyToHolder == \A c \in Clients : \A o \in view[c] : o.ask => o.opener = c

\* Reachability: with these windows, the account is never signed in. A check that must FAIL for the design to work
\* from them (MCSignInPasteRemote.cfg), and must pass for a design that keeps them out (WSignInPasteLocalOnly).
NeverSignedIn == ~signedin

EndedStaysEnded ==
    [][\A i \in Ids : flow[i].st \in {"captured", "failed", "expired", "dropped"} => flow'[i] = flow[i]]_vars
RunningEnds == \A i \in Ids : flow[i].st \in Running ~> flow[i].st \notin Running
=============================================================================
