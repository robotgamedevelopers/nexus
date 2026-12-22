----------------------------- MODULE OutboundCall -----------------------------
\* One outbound connection (app/outbound/connection.cpp: an HTTPS call, or one nexus_mail IMAP or SMTP session), one
\* action per step the code reports to its observer: Dial, Handshake, Lease, Send, ReadTo, Finish; beside them the clock
\* (Tick) and a cancel request. A conversation reads before it sends (a server's greeting) and sends again after reading.
\*
\* pqOk is the connection's check passed: a hybrid post-quantum TLS 1.3 handshake with a verified peer, or (nexus_mail's
\* tls=false, as v1) a connection without TLS to 127.0.0.1 or ::1, which the code allows to no other host and refuses
\* before it dials (Connection::open; outbound_mail_test test_loopback_plaintext).
\*
\* What it holds the code to:
\*   - the credential is leased, and a request byte is sent, only after the handshake passed the post-quantum check;
\*   - a classical (or unverified) handshake ends refused;
\*   - the body kept never exceeds Bound + 1 bytes (the code reads at most that), and an ok answer is within Bound;
\*   - no step makes progress at or past the deadline, or after a cancel request;
\*   - when the call is done the credential is gone from memory, and no error carries it.
\*
\* Fault, a constant, turns on one deliberate break for the reversed witnesses (witnesses/*.cfg): each must make TLC
\* report the invariant it breaks. "none" is the code.
EXTENDS Naturals

CONSTANTS Bound, Deadline, MaxChunk, Fault

ASSUME Bound \in Nat /\ Deadline \in Nat \ {0} /\ MaxChunk \in Nat \ {0}
ASSUME Fault \in {"none", "lease-early", "send-classical", "keep-secret", "unbounded", "late", "unredacted"}

Phases == {"idle", "dialing", "verified", "leased", "sending", "reading", "done"}
Outcomes == {"ok", "refused", "failed", "timed_out", "cancelled", "too_large"}

VARIABLES phase, handshook, pqOk, secretHeld, sentAny, sentAll, received, outcome, now, cancelReq, lateProgress,
          errorHasSecret

vars == <<phase, handshook, pqOk, secretHeld, sentAny, sentAll, received, outcome, now, cancelReq, lateProgress,
          errorHasSecret>>

Min(a, b) == IF a < b THEN a ELSE b

Init ==
    /\ phase = "idle"
    /\ handshook = FALSE
    /\ pqOk = FALSE
    /\ secretHeld = FALSE
    /\ sentAny = FALSE
    /\ sentAll = FALSE
    /\ received = 0
    /\ outcome = "none"
    /\ now = 0
    /\ cancelReq = FALSE
    /\ lateProgress = FALSE
    /\ errorHasSecret = FALSE

\* The code checks the clock and the cancel flag after every backend operation and takes a step only when neither
\* stops it. Under the fault "late" it does not.
OnTime == now < Deadline /\ ~cancelReq
Progress == (OnTime \/ Fault = "late") /\ lateProgress' = (lateProgress \/ ~OnTime)

\* A new call (the walk's next one): everything as at Init.
Begin ==
    /\ phase \in {"idle", "done"}
    /\ phase' = "idle"
    /\ handshook' = FALSE
    /\ pqOk' = FALSE
    /\ secretHeld' = FALSE
    /\ sentAny' = FALSE
    /\ sentAll' = FALSE
    /\ received' = 0
    /\ outcome' = "none"
    /\ now' = 0
    /\ cancelReq' = FALSE
    /\ lateProgress' = FALSE
    /\ errorHasSecret' = FALSE

Dial ==
    /\ phase = "idle"
    /\ Progress
    /\ phase' = "dialing"
    /\ UNCHANGED <<handshook, pqOk, secretHeld, sentAny, sentAll, received, outcome, now, cancelReq, errorHasSecret>>

\* The handshake completed; pq is whether what it negotiated passed broker::verify_pq_tls.
Handshake(pq) ==
    /\ phase = "dialing"
    /\ ~handshook
    /\ Progress
    /\ handshook' = TRUE
    /\ pqOk' = pq
    /\ phase' = IF pq THEN "verified" ELSE "dialing"
    /\ UNCHANGED <<secretHeld, sentAny, sentAll, received, outcome, now, cancelReq, errorHasSecret>>

Lease ==
    /\ \/ phase = "verified"
       \/ Fault = "lease-early" /\ phase = "dialing"
    /\ ~secretHeld
    /\ Progress
    /\ phase' = "leased"
    /\ secretHeld' = TRUE
    /\ UNCHANGED <<handshook, pqOk, sentAny, sentAll, received, outcome, now, cancelReq, errorHasSecret>>

\* Some of the request went out; all says whether that was the last of it. A conversation (a mail session) sends
\* again after reading.
Send(all) ==
    /\ \/ phase \in {"verified", "leased", "sending", "reading"}
       \/ Fault = "send-classical" /\ phase = "dialing" /\ handshook
    /\ Progress
    /\ sentAny' = TRUE
    /\ sentAll' = all
    /\ phase' = IF all THEN "reading" ELSE "sending"
    /\ UNCHANGED <<handshook, pqOk, secretHeld, received, outcome, now, cancelReq, errorHasSecret>>

\* A read: the answer kept grows by at most MaxChunk (the walk's largest read), and never past Bound + 1 (the code keeps
\* no more). v is what is kept after it. A conversation reads the server's greeting before it sends anything.
ReadTo(v) ==
    /\ phase \in {"verified", "leased", "reading"}
    /\ received <= Bound
    /\ Progress
    /\ v >= received
    /\ v <= received + MaxChunk
    /\ (Fault = "unbounded" \/ v <= Bound + 1)
    /\ received' = v
    /\ phase' = "reading"
    /\ UNCHANGED <<handshook, pqOk, secretHeld, sentAny, sentAll, outcome, now, cancelReq, errorHasSecret>>

Finish(o) ==
    /\ phase # "done"
    \* After a handshake that failed the check the code refuses at once: nothing else can end it.
    /\ (handshook /\ ~pqOk) => o = "refused"
    /\ (CASE o = "ok"        -> (phase = "reading" /\ sentAll /\ received <= Bound /\ OnTime)
          [] o = "refused"   -> (phase = "idle" \/ (phase = "dialing" /\ handshook /\ ~pqOk))
          [] o = "too_large" -> phase = "reading"
          [] o = "timed_out" -> (phase # "idle" /\ now >= Deadline)
          [] o = "cancelled" -> (phase # "idle" /\ cancelReq)
          [] o = "failed"    -> TRUE)
    /\ phase' = "done"
    /\ outcome' = o
    /\ secretHeld' = (Fault = "keep-secret" /\ secretHeld)
    /\ errorHasSecret' = (Fault = "unredacted" /\ secretHeld)
    /\ UNCHANGED <<handshook, pqOk, sentAny, sentAll, received, now, cancelReq, lateProgress>>

Tick ==
    /\ phase \notin {"idle", "done"}
    /\ now < Deadline
    /\ now' = now + 1
    /\ UNCHANGED <<phase, handshook, pqOk, secretHeld, sentAny, sentAll, received, outcome, cancelReq, lateProgress,
                   errorHasSecret>>

CancelRequest ==
    /\ phase \notin {"idle", "done"}
    /\ ~cancelReq
    /\ cancelReq' = TRUE
    /\ UNCHANGED <<phase, handshook, pqOk, secretHeld, sentAny, sentAll, received, outcome, now, lateProgress,
                   errorHasSecret>>

Next ==
    \/ Begin
    \/ Dial
    \/ \E pq \in BOOLEAN : Handshake(pq)
    \/ Lease
    \/ \E all \in BOOLEAN : Send(all)
    \/ \E v \in 0..(Bound + 1 + MaxChunk) : ReadTo(v)
    \/ \E o \in Outcomes : Finish(o)
    \/ Tick
    \/ CancelRequest

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in Phases
    /\ handshook \in BOOLEAN /\ pqOk \in BOOLEAN /\ secretHeld \in BOOLEAN
    /\ sentAny \in BOOLEAN /\ sentAll \in BOOLEAN
    /\ received \in 0..(Bound + 1 + MaxChunk + MaxChunk)
    /\ outcome \in Outcomes \cup {"none"}
    /\ now \in 0..Deadline
    /\ cancelReq \in BOOLEAN /\ lateProgress \in BOOLEAN /\ errorHasSecret \in BOOLEAN

\* The credential is in memory only after a post-quantum handshake.
PostQuantumBeforeSecret == secretHeld => pqOk
\* No request byte goes to a peer whose handshake did not pass.
PostQuantumBeforeBytes == sentAny => pqOk
\* A classical or unverified handshake ends refused.
ClassicalRefused == (phase = "done" /\ handshook /\ ~pqOk) => outcome = "refused"
\* Done means the credential is wiped.
SecretWipedWhenDone == phase = "done" => ~secretHeld
\* The body kept is bounded, and an ok answer is within the bound.
KeptWithinBound == received <= Bound + 1
OkWithinBound == (phase = "done" /\ outcome = "ok") => (received <= Bound /\ sentAll)
\* Nothing moves on at or past the deadline, or after a cancel request.
NoLateProgress == ~lateProgress
TimedOutOnlyPastDeadline == (phase = "done" /\ outcome = "timed_out") => now >= Deadline
\* No error carries the credential.
ErrorsCarryNoSecret == ~errorHasSecret
=============================================================================
