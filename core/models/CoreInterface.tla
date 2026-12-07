---------------------------- MODULE CoreInterface ----------------------------
(***************************************************************************)
(* nexus core, layer 6: the core/application interface (core/interface/    *)
(* interface.h). Binary framing over layer 1's stream, versioned Hello     *)
(* handshake (major, min_minor), pre-hello/duplicate-hello guards, bounded *)
(* whole frames, handle pairing, and the structural rescue-chord guard.    *)
(*                                                                         *)
(* Mode "interface" is the code. The reversed witnesses (witnesses/):      *)
(*   "badmajor"    accepts Hello with major # CoreMajor (VersionSafe)      *)
(*   "badminor"    accepts Hello with minMinor > CoreMinor (VersionSafe)   *)
(*   "prehello"    delivers a non-hello message before Hello (HandshakeFirst)*)
(*   "duphello"    accepts a second Hello after handshake (HandshakeFirst) *)
(*   "rescueleak"  delivers the rescue chord to the window                 *)
(*                 (RescueNeverDelivered)                                  *)
(*   "badframe"    accepts a zero, truncated, or oversize frame            *)
(*                 (FramesBounded)                                         *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS CoreMajor, CoreMinor, MaxFrame, AppMajors, AppMinMinors, MaxWire, Mode

ASSUME Mode \in {"interface", "badmajor", "badminor", "prehello", "duphello", "rescueleak", "badframe", "badhandle"}

VARIABLES
    phase,             \* "awaiting_hello", "accepted", "ready", "refused", "closed"
    peerMajor,         \* 0 before accepted Hello, else accepted major
    peerMinMinor,      \* 0 before accepted Hello, else accepted min_minor
    peerSide,          \* "none", "server", "window"
    helloCount,        \* number of accepted Hello handshakes in this session
    wire,              \* sequence of binary frames in transit
    rescueDelivered,   \* sticky latch: TRUE iff any rescue chord reached delivery
    preHelloDelivered, \* sticky latch: TRUE iff any non-hello delivered before Hello
    badFrameDelivered  \* sticky latch: TRUE iff any truncated/zero/oversize frame accepted

vars == <<phase, peerMajor, peerMinMinor, peerSide, helloCount, wire,
          rescueDelivered, preHelloDelivered, badFrameDelivered>>

Sides == {"server", "window"}
MsgKinds == {"ready", "msg", "surface", "input"}
Sizes == {0, 1, MaxFrame + 1}

FrameRec(k, sd, maj, mmin, sz, tr, res, hdl) ==
    [kind |-> k, side |-> sd, major |-> maj, minMinor |-> mmin,
     size |-> sz, truncated |-> tr, rescue |-> res, hasHandle |-> hdl]

Init ==
    /\ phase = "awaiting_hello"
    /\ peerMajor = 0
    /\ peerMinMinor = 0
    /\ peerSide = "none"
    /\ helloCount = 0
    /\ wire = <<>>
    /\ rescueDelivered = FALSE
    /\ preHelloDelivered = FALSE
    /\ badFrameDelivered = FALSE

\* Enqueue a Hello frame (valid or malformed/version-mismatched).
QueueHello(sd, maj, mmin, sz, tr) ==
    /\ Len(wire) < MaxWire
    /\ wire' = Append(wire, FrameRec("hello", sd, maj, mmin, sz, tr, FALSE, FALSE))
    /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                 rescueDelivered, preHelloDelivered, badFrameDelivered>>

\* Enqueue a non-hello frame (valid or adversarial: pre-hello, rescue chord, bad frame, missing handle).
QueueMsg(k, sz, tr, res, hdl) ==
    /\ Len(wire) < MaxWire
    /\ (k = "input" \/ ~res)
    /\ wire' = Append(wire, FrameRec(k, "none", 0, 0, sz, tr, res, hdl))
    /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                 rescueDelivered, preHelloDelivered, badFrameDelivered>>

\* Core outbound Input guard: rescue chord is blocked before encoding onto wire (except under "rescueleak").
CoreSendInput(res, sz) ==
    /\ phase \in {"accepted", "ready"}
    /\ peerSide = "window"
    /\ Len(wire) < MaxWire
    /\ sz > 0 /\ sz <= MaxFrame
    /\ IF res /\ Mode # "rescueleak"
       THEN UNCHANGED vars
       ELSE /\ wire' = Append(wire, FrameRec("input", "none", 0, 0, sz, FALSE, res, FALSE))
            /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                         rescueDelivered, preHelloDelivered, badFrameDelivered>>

\* Receive and validate the head frame on the wire.
RecvFrame ==
    /\ Len(wire) > 0
    /\ LET f == Head(wire)
           badFrame == f.truncated \/ f.size = 0 \/ f.size > MaxFrame
           majorOk == (f.major = CoreMajor) \/ (Mode = "badmajor")
           minorOk == (f.minMinor <= CoreMinor) \/ (Mode = "badminor")
           handleOk == /\ (f.kind = "surface" => f.hasHandle)
                       /\ (f.kind \in {"hello", "ready", "input"} => ~f.hasHandle)
           sideOk == (f.kind \in {"surface", "input"} => peerSide = "window")
       IN
       /\ wire' = Tail(wire)
       /\ IF phase \in {"refused", "closed"} THEN
             UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                         rescueDelivered, preHelloDelivered, badFrameDelivered>>
          ELSE IF badFrame THEN
             IF Mode = "badframe" THEN
                /\ badFrameDelivered' = TRUE
                /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered>>
             ELSE
                /\ phase' = "refused"
                /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, badFrameDelivered>>
          ELSE IF f.kind = "hello" THEN
             IF phase \in {"accepted", "ready"} THEN
                IF Mode = "duphello" /\ ~f.hasHandle THEN
                   /\ helloCount' = IF helloCount < 2 THEN helloCount + 1 ELSE 2
                   /\ peerSide' = f.side
                   /\ UNCHANGED <<phase, peerMajor, peerMinMinor,
                                  rescueDelivered, preHelloDelivered, badFrameDelivered>>
                ELSE
                   /\ phase' = "refused"
                   /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                                  rescueDelivered, preHelloDelivered, badFrameDelivered>>
             ELSE IF ~f.hasHandle /\ f.side \in Sides /\ majorOk /\ minorOk THEN
                /\ phase' = "accepted"
                /\ peerMajor' = f.major
                /\ peerMinMinor' = f.minMinor
                /\ peerSide' = f.side
                /\ helloCount' = 1
                /\ UNCHANGED <<rescueDelivered, preHelloDelivered, badFrameDelivered>>
             ELSE
                /\ phase' = "refused"
                /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, badFrameDelivered>>
          ELSE IF phase = "awaiting_hello" THEN
             IF Mode = "prehello" THEN
                /\ preHelloDelivered' = TRUE
                /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, badFrameDelivered>>
             ELSE
                /\ phase' = "refused"
                /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, badFrameDelivered>>
          ELSE IF f.kind = "input" /\ f.rescue THEN
             IF Mode = "rescueleak" THEN
                /\ rescueDelivered' = TRUE
                /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                               preHelloDelivered, badFrameDelivered>>
             ELSE
                /\ phase' = "refused"
                /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, badFrameDelivered>>
          ELSE IF ~handleOk \/ ~sideOk THEN
             IF ~handleOk /\ sideOk /\ Mode = "badhandle" THEN
                /\ badFrameDelivered' = TRUE
                /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered>>
             ELSE
                /\ phase' = "refused"
                /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, badFrameDelivered>>
          ELSE
             /\ phase' = IF f.kind = "ready" THEN "ready" ELSE phase
             /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                            rescueDelivered, preHelloDelivered, badFrameDelivered>>

CloseSession ==
    /\ wire = <<>>
    /\ phase \in {"awaiting_hello", "accepted", "ready", "refused"}
    /\ phase' = "closed"
    /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount, wire,
                 rescueDelivered, preHelloDelivered, badFrameDelivered>>

NewSession ==
    /\ wire = <<>>
    /\ phase \in {"refused", "closed"}
    /\ phase' = "awaiting_hello"
    /\ peerMajor' = 0
    /\ peerMinMinor' = 0
    /\ peerSide' = "none"
    /\ helloCount' = 0
    /\ UNCHANGED <<wire, rescueDelivered, preHelloDelivered, badFrameDelivered>>

Next ==
    \/ \E sd \in Sides, maj \in AppMajors, mmin \in AppMinMinors, sz \in Sizes, tr \in BOOLEAN :
           QueueHello(sd, maj, mmin, sz, tr)
    \/ \E k \in MsgKinds, sz \in Sizes, tr \in BOOLEAN, res \in BOOLEAN, hdl \in BOOLEAN :
           QueueMsg(k, sz, tr, res, hdl)
    \/ \E res \in BOOLEAN : CoreSendInput(res, 1)
    \/ RecvFrame
    \/ CloseSession
    \/ NewSession

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ phase \in {"awaiting_hello", "accepted", "ready", "refused", "closed"}
    /\ peerMajor \in {0} \cup AppMajors
    /\ peerMinMinor \in {0} \cup AppMinMinors
    /\ peerSide \in {"none", "server", "window"}
    /\ helloCount \in 0..2
    /\ rescueDelivered \in BOOLEAN
    /\ preHelloDelivered \in BOOLEAN
    /\ badFrameDelivered \in BOOLEAN

VersionSafe ==
    (phase \in {"accepted", "ready"}) => (peerMajor = CoreMajor /\ peerMinMinor <= CoreMinor)

HandshakeFirst ==
    (~preHelloDelivered) /\ (helloCount <= 1)

RescueNeverDelivered == ~rescueDelivered

FramesBounded == ~badFrameDelivered
=============================================================================
