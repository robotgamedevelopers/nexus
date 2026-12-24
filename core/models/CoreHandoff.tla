------------------------------ MODULE CoreHandoff ------------------------------
(***************************************************************************)
(* The Windows handle handoff (core/platform/win32.cpp send_handle and      *)
(* recv_handle_timeout; its portable part core/platform/handoff.h).         *)
(*                                                                         *)
(* The sender stages a private duplicate of the handle in its own handle   *)
(* table and writes a frame: the staged handle's value and a fresh nonce.  *)
(* Two named objects carry the handoff, named by the sender's pid, the     *)
(* handle value and the nonce: a one-shot claim (an auto-reset event made  *)
(* signalled; whoever takes it, the receiver to duplicate or the sender to *)
(* cancel, is the only one that may) and the ACK (set by the receiver      *)
(* after its duplicate). The receiver opens both by the frame's name,      *)
(* takes the claim, duplicates the staged handle into itself (never with   *)
(* DUPLICATE_CLOSE_SOURCE: it never closes a handle in another process),   *)
(* and sets the ACK. Only the sender ever closes its staged duplicate:     *)
(* when the ACK is set, or when its deadline passes or its channel closes  *)
(* and it takes the claim itself, or when it cannot take the claim and the *)
(* receiver that took it has died.                                         *)
(*                                                                         *)
(* The sender's handle table is Slots: a closed slot's value is given to   *)
(* the next staging, as Windows reuses handle values, so a stale frame can *)
(* name a slot that now holds another handoff's handle. Each staging draws *)
(* a fresh nonce from 1..MaxNonce; a handoff is named by its nonce. Any    *)
(* frame ever written may be presented to the receiver again: a replay, or *)
(* a stale frame naming a slot since reused. The model's frames are only  *)
(* those written: a frame with a live handoff's nonce that was never        *)
(* written is not modelled. The nonce is not secret: it is in the objects'  *)
(* names (Local\nx-hc-..., Local\nx-ha-...), which any process of the     *)
(* same user can list. That is no new exposure: a same-user process can     *)
(* already OpenProcess(PROCESS_DUP_HANDLE) the sender and take any of its   *)
(* handles. The nonce binds a frame to one handoff against stale and        *)
(* replayed frames; it is not a secret against the same user.               *)
(* The one case that would make it new: a Windows child walled with a       *)
(* low-integrity token that can still open the claim for SYNCHRONIZE could  *)
(* take it and so withdraw the handoff before the receiver takes it. That   *)
(* is denial of service only (no handle crosses), and is a roadmap note.    *)
(*                                                                         *)
(* Mode "right" is the code. The reversed witnesses (witnesses/):          *)
(*   "closesource" the receiver duplicates with DUPLICATE_CLOSE_SOURCE: it  *)
(*                 closes the sender's slot from outside, so a handle is   *)
(*                 closed that its owner has not retired, and the owner     *)
(*                 closes the value again later (OwnerCloses, NoDoubleClose *)
(*                 fail)                                                    *)
(*   "nononce"     the objects are named by pid and handle value alone: a   *)
(*                 stale frame naming a reused slot opens the new handoff's *)
(*                 objects, takes its claim and sets its ACK (NoStaleAck    *)
(*                 fails)                                                   *)
(*   "noclaim"     no claim: the receiver checks the ACK is unset and the   *)
(*                 sender cancels on its deadline without asking, so the    *)
(*                 sender closes and reuses the slot between the receiver's *)
(*                 check and its duplicate (TakesItsOwn fails)              *)
(***************************************************************************)
EXTENDS Naturals, FiniteSets

CONSTANTS Slots, MaxNonce, Mode

ASSUME Mode \in {"right", "closesource", "nononce", "noclaim"}

Nonces == 1..MaxNonce

VARIABLES
    table,    \* table[s]: the handoff whose staged duplicate is in slot s, 0 when the slot is free
    phase,    \* phase[n]: "none" (not staged yet), "staged", "closed" (the sender retired it)
    slot,     \* slot[n]: the slot handoff n was staged in, 0 before
    claim,    \* claim[n]: "free", "receiver", "sender"
    acked,    \* acked[n]: n's ACK is set
    ackFrom,  \* ackFrom[n]: the nonces of the frames whose take set n's ACK
    closes,   \* closes[n]: how many times handoff n's staged duplicate was closed, by anyone
    sent,     \* the frames written: <<slot, nonce>>
    rx,       \* the receiver's take: st "idle", "opened", "claimed", "duped"; the frame; the handoff opened
    got,      \* <<frame nonce, the handoff whose duplicate the receiver got>> for each duplicate taken
    alive,    \* the receiver process lives
    next      \* the next nonce to draw

vars == <<table, phase, slot, claim, acked, ackFrom, closes, sent, rx, got, alive, next>>

Idle == [st |-> "idle", frame |-> <<0, 0>>, target |-> 0]

TypeOK ==
    /\ table \in [Slots -> 0..MaxNonce]
    /\ phase \in [Nonces -> {"none", "staged", "closed"}]
    /\ slot \in [Nonces -> {0} \cup Slots]
    /\ claim \in [Nonces -> {"free", "receiver", "sender"}]
    /\ acked \in [Nonces -> BOOLEAN]
    /\ ackFrom \in [Nonces -> SUBSET Nonces]
    /\ closes \in [Nonces -> Nat]
    /\ sent \subseteq (Slots \X Nonces)
    /\ rx.st \in {"idle", "opened", "claimed", "duped"}
    /\ got \subseteq (Nonces \X Nonces)
    /\ alive \in BOOLEAN
    /\ next \in 1..(MaxNonce + 1)

Init ==
    /\ table = [s \in Slots |-> 0]
    /\ phase = [n \in Nonces |-> "none"]
    /\ slot = [n \in Nonces |-> 0]
    /\ claim = [n \in Nonces |-> "free"]
    /\ acked = [n \in Nonces |-> FALSE]
    /\ ackFrom = [n \in Nonces |-> {}]
    /\ closes = [n \in Nonces |-> 0]
    /\ sent = {}
    /\ rx = Idle
    /\ got = {}
    /\ alive = TRUE
    /\ next = 1

\* send_handle: duplicate into a free slot (the lowest value the table hands out is not assumed: any free one), make
\* the two objects under a fresh nonce, write the frame.
Stage(s) ==
    /\ alive /\ next <= MaxNonce /\ table[s] = 0
    /\ table' = [table EXCEPT ![s] = next]
    /\ phase' = [phase EXCEPT ![next] = "staged"]
    /\ slot' = [slot EXCEPT ![next] = s]
    /\ sent' = sent \cup {<<s, next>>}
    /\ next' = next + 1
    /\ UNCHANGED <<claim, acked, ackFrom, closes, rx, got, alive>>

\* The handoffs whose objects the frame's name opens. The objects live until their handoff is retired.
Named(f) == {m \in Nonces : phase[m] = "staged" /\ slot[m] = f[1] /\ (Mode = "nononce" \/ m = f[2])}

\* recv_handle: open the frame's two objects by name, or refuse (nothing is named so: a forged, replayed or stale
\* frame whose handoff is gone). t is the handoff opened, 0 for a refusal.
RecvOpen(f, t) ==
    /\ alive /\ rx.st = "idle" /\ f \in sent
    /\ IF Named(f) = {} THEN t = 0 ELSE t \in Named(f)
    /\ rx' = IF t = 0 THEN Idle ELSE [st |-> "opened", frame |-> f, target |-> t]
    /\ UNCHANGED <<table, phase, slot, claim, acked, ackFrom, closes, sent, got, alive, next>>

\* Take the claim, or refuse: the sender cancelled, or another take holds it. Mode "noclaim": only check the ACK is
\* unset (#1361's check).
RecvClaim ==
    /\ alive /\ rx.st = "opened"
    /\ LET t == rx.target IN
         IF Mode = "noclaim"
           THEN /\ rx' = IF acked[t] THEN Idle ELSE [rx EXCEPT !.st = "claimed"]
                /\ UNCHANGED claim
           ELSE IF claim[t] = "free"
             THEN /\ claim' = [claim EXCEPT ![t] = "receiver"]
                  /\ rx' = [rx EXCEPT !.st = "claimed"]
             ELSE /\ rx' = Idle
                  /\ UNCHANGED claim
    /\ UNCHANGED <<table, phase, slot, acked, ackFrom, closes, sent, got, alive, next>>

\* DuplicateHandle from the sender's slot the frame names, whatever that slot holds now (a free slot: the duplicate
\* fails). Mode "closesource": DUPLICATE_CLOSE_SOURCE, so the slot is closed in the sender from outside.
RecvDup ==
    /\ alive /\ rx.st = "claimed"
    /\ LET s == rx.frame[1]
           o == table[s] IN
         /\ got' = IF o = 0 THEN got ELSE got \cup {<<rx.frame[2], o>>}
         /\ IF Mode = "closesource" /\ o # 0
              THEN /\ closes' = [closes EXCEPT ![o] = @ + 1]
                   /\ table' = [table EXCEPT ![s] = 0]
              ELSE UNCHANGED <<closes, table>>
    /\ rx' = [rx EXCEPT !.st = "duped"]
    /\ UNCHANGED <<phase, slot, claim, acked, ackFrom, sent, alive, next>>

\* Set the ACK of the handoff opened (whether or not the duplicate succeeded), close the objects.
RecvAck ==
    /\ alive /\ rx.st = "duped"
    /\ acked' = [acked EXCEPT ![rx.target] = TRUE]
    /\ ackFrom' = [ackFrom EXCEPT ![rx.target] = @ \cup {rx.frame[2]}]
    /\ rx' = Idle
    /\ UNCHANGED <<table, phase, slot, claim, closes, sent, got, alive, next>>

\* The receiver process dies, wherever its take was; its open objects close with it.
Die ==
    /\ alive
    /\ alive' = FALSE
    /\ rx' = Idle
    /\ UNCHANGED <<table, phase, slot, claim, acked, ackFrom, closes, sent, got, next>>

\* The sender closes its own staged value: CloseHandle(slot[n]) closes whatever is in that slot now.
Close(n) ==
    LET s == slot[n]
        o == table[s] IN
      /\ closes' = IF o = 0 THEN closes ELSE [closes EXCEPT ![o] = @ + 1]
      /\ table' = [table EXCEPT ![s] = 0]
      /\ phase' = [phase EXCEPT ![n] = "closed"]

\* The sender settles handoff n (handoff.h settle): its wait saw the ACK, or (deadline) its deadline passed or its
\* channel closed. The ACK set: retire. Otherwise take the claim and retire; a claim the receiver holds: retire only
\* when the receiver is dead, else keep (the wait is armed again). Mode "noclaim": retire at the deadline.
Settle(n, deadline) ==
    /\ phase[n] = "staged"
    /\ deadline \/ acked[n]
    /\ IF acked[n]
         THEN Close(n) /\ UNCHANGED claim
         ELSE IF Mode = "noclaim"
           THEN Close(n) /\ UNCHANGED claim
           ELSE IF claim[n] = "free"
             THEN Close(n) /\ claim' = [claim EXCEPT ![n] = "sender"]
             ELSE IF ~alive
               THEN Close(n) /\ UNCHANGED claim
               ELSE UNCHANGED <<closes, table, phase, claim>>
    /\ UNCHANGED <<slot, acked, ackFrom, sent, rx, got, alive, next>>

Next ==
    \/ \E s \in Slots : Stage(s)
    \/ \E f \in sent, t \in 0..MaxNonce : RecvOpen(f, t)
    \/ RecvClaim \/ RecvDup \/ RecvAck \/ Die
    \/ \E n \in Nonces, d \in BOOLEAN : Settle(n, d)

\* The receiver, once it has a claim, finishes its take; the sender's wait ends (the ACK, or its deadline).
Fairness ==
    /\ WF_vars(RecvClaim) /\ WF_vars(RecvDup) /\ WF_vars(RecvAck)
    /\ \A n \in Nonces : WF_vars(Settle(n, TRUE))

Spec == Init /\ [][Next]_vars /\ Fairness

\* Each staged duplicate is closed at most once.
NoDoubleClose == \A n \in Nonces : closes[n] <= 1
\* Only its owner closes a staged duplicate, and only by retiring it: never a close from another process.
OwnerCloses == \A n \in Nonces : closes[n] > 0 => phase[n] = "closed"
\* A retired handoff's duplicate was closed: retiring closes what it staged, not some other value.
RetiredClosed == \A n \in Nonces : phase[n] = "closed" => closes[n] = 1
\* The receiver only ever gets the handle the frame it read was written for.
TakesItsOwn == \A p \in got : p[1] = p[2]
\* An ACK is set only by a take of a frame written for that handoff: never by a stale or forged nonce.
NoStaleAck == \A n \in Nonces : ackFrom[n] \subseteq {n}
\* Every staged duplicate is closed in the end, by its owner: no leak, whatever the receiver does.
AllRetire == \A n \in Nonces : (phase[n] = "staged") ~> (phase[n] = "closed")
================================================================================
