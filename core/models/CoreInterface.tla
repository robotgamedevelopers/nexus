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
(*   "oldpeer"     sends or takes a message of minor 1 (an unchanged       *)
(*                 answer, a paste) with a peer that speaks minor 0        *)
(*                 (NewOnlyToNew)                                          *)
(***************************************************************************)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS CoreMajor, CoreMinor, MaxFrame, AppMajors, AppMinMinors, AppMinors, MaxWire, Mode

ASSUME Mode \in {"interface", "badmajor", "badminor", "prehello", "duphello", "rescueleak", "badframe", "badhandle", "oldpeer"}

VARIABLES
    phase,             \* "awaiting_hello", "accepted", "ready", "refused", "closed"
    peerMajor,         \* 0 before accepted Hello, else accepted major
    peerMinMinor,      \* 0 before accepted Hello, else accepted min_minor
    peerSide,          \* "none", "server", "window"
    helloCount,        \* number of accepted Hello handshakes in this session
    wire,              \* sequence of binary frames in transit
    rescueDelivered,   \* sticky latch: TRUE iff any rescue chord reached delivery
    preHelloDelivered, \* sticky latch: TRUE iff any non-hello delivered before Hello
    badFrameDelivered, \* sticky latch: TRUE iff any truncated/zero/oversize frame accepted
    minor,             \* the minor both sides speak: 0 before accepted Hello, else the lower of the two
    newToOld           \* sticky latch: TRUE iff a message of minor 1 passed in a session of minor 0

vars == <<phase, peerMajor, peerMinMinor, peerSide, helloCount, wire,
          rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>

Sides == {"server", "window"}
MsgKinds == {"ready", "msg", "surface", "input", "unchanged", "paste"}
Minor1Kinds == {"unchanged", "paste"}
Lower(a, b) == IF a < b THEN a ELSE b
Sizes == {0, 1, MaxFrame + 1}

FrameRec(k, sd, maj, mmin, mnr, sz, tr, res, hdl) ==
    [kind |-> k, side |-> sd, major |-> maj, minMinor |-> mmin, minor |-> mnr,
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
    /\ minor = 0
    /\ newToOld = FALSE

\* Enqueue a Hello frame (valid or malformed/version-mismatched).
QueueHello(sd, maj, mmin, mnr, sz, tr) ==
    /\ Len(wire) < MaxWire
    /\ wire' = Append(wire, FrameRec("hello", sd, maj, mmin, mnr, sz, tr, FALSE, FALSE))
    /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                 rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>

\* Enqueue a non-hello frame (valid or adversarial: pre-hello, rescue chord, bad frame, missing handle).
QueueMsg(k, sz, tr, res, hdl) ==
    /\ Len(wire) < MaxWire
    /\ (k = "input" \/ ~res)
    /\ wire' = Append(wire, FrameRec(k, "none", 0, 0, 0, sz, tr, res, hdl))
    /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                 rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>

\* Core outbound Input guard: rescue chord is blocked before encoding onto wire (except under "rescueleak").
CoreSendInput(res, sz) ==
    /\ phase \in {"accepted", "ready"}
    /\ peerSide = "window"
    /\ Len(wire) < MaxWire
    /\ sz > 0 /\ sz <= MaxFrame
    /\ IF res /\ Mode # "rescueleak"
       THEN UNCHANGED vars
       ELSE /\ wire' = Append(wire, FrameRec("input", "none", 0, 0, 0, sz, FALSE, res, FALSE))
            /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                         rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>

\* Core's paste: sent as one only to a window that speaks minor 1 (interface::input_for_minor and Session::send).
CoreSendPaste(sz, hdl) ==
    /\ phase \in {"accepted", "ready"}
    /\ peerSide = "window"
    /\ Len(wire) < MaxWire
    /\ sz > 0 /\ sz <= MaxFrame
    /\ IF minor < 1 /\ Mode # "oldpeer"
       THEN UNCHANGED vars
       ELSE /\ wire' = Append(wire, FrameRec("paste", "none", 0, 0, 0, sz, FALSE, FALSE, hdl))
            /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                         rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>

\* Receive and validate the head frame on the wire.
RecvFrame ==
    /\ Len(wire) > 0
    /\ LET f == Head(wire)
           badFrame == f.truncated \/ f.size = 0 \/ f.size > MaxFrame
           majorOk == (f.major = CoreMajor) \/ (Mode = "badmajor")
           minorOk == f.minMinor <= f.minor /\ ((f.minMinor <= CoreMinor) \/ (Mode = "badminor"))
           handleOk == /\ (f.kind = "surface" => f.hasHandle)
                       /\ (f.kind \in {"hello", "ready", "input", "unchanged"} => ~f.hasHandle)
           sideOk == (f.kind \in {"surface", "input", "unchanged", "paste"} => peerSide = "window")
           formOk == (f.kind \in Minor1Kinds => minor >= 1)
       IN
       /\ wire' = Tail(wire)
       /\ IF phase \in {"refused", "closed"} THEN
             UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                         rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>
          ELSE IF badFrame THEN
             IF Mode = "badframe" THEN
                /\ badFrameDelivered' = TRUE
                /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, minor, newToOld>>
             ELSE
                /\ phase' = "refused"
                /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>
          ELSE IF f.kind = "hello" THEN
             IF phase \in {"accepted", "ready"} THEN
                IF Mode = "duphello" /\ ~f.hasHandle THEN
                   /\ helloCount' = IF helloCount < 2 THEN helloCount + 1 ELSE 2
                   /\ peerSide' = f.side
                   /\ UNCHANGED <<phase, peerMajor, peerMinMinor,
                                  rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>
                ELSE
                   /\ phase' = "refused"
                   /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                                  rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>
             ELSE IF ~f.hasHandle /\ f.side \in Sides /\ majorOk /\ minorOk THEN
                /\ phase' = "accepted"
                /\ peerMajor' = f.major
                /\ peerMinMinor' = f.minMinor
                /\ peerSide' = f.side
                /\ helloCount' = 1
                /\ minor' = Lower(f.minor, CoreMinor)
                /\ UNCHANGED <<rescueDelivered, preHelloDelivered, badFrameDelivered, newToOld>>
             ELSE
                /\ phase' = "refused"
                /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>
          ELSE IF phase = "awaiting_hello" THEN
             IF Mode = "prehello" THEN
                /\ preHelloDelivered' = TRUE
                /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, badFrameDelivered, minor, newToOld>>
             ELSE
                /\ phase' = "refused"
                /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>
          ELSE IF f.kind = "input" /\ f.rescue THEN
             IF Mode = "rescueleak" THEN
                /\ rescueDelivered' = TRUE
                /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                               preHelloDelivered, badFrameDelivered, minor, newToOld>>
             ELSE
                /\ phase' = "refused"
                /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>
          ELSE IF ~handleOk \/ ~sideOk THEN
             IF ~handleOk /\ sideOk /\ Mode = "badhandle" THEN
                /\ badFrameDelivered' = TRUE
                /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, minor, newToOld>>
             ELSE
                /\ phase' = "refused"
                /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>
          ELSE IF ~formOk THEN
             IF Mode = "oldpeer" THEN
                /\ newToOld' = TRUE
                /\ UNCHANGED <<phase, peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, badFrameDelivered, minor>>
             ELSE
                /\ phase' = "refused"
                /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                               rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>
          ELSE
             /\ phase' = IF f.kind = "ready" THEN "ready" ELSE phase
             /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount,
                            rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>

CloseSession ==
    /\ wire = <<>>
    /\ phase \in {"awaiting_hello", "accepted", "ready", "refused"}
    /\ phase' = "closed"
    /\ UNCHANGED <<peerMajor, peerMinMinor, peerSide, helloCount, wire,
                 rescueDelivered, preHelloDelivered, badFrameDelivered, minor, newToOld>>

NewSession ==
    /\ wire = <<>>
    /\ phase \in {"refused", "closed"}
    /\ phase' = "awaiting_hello"
    /\ peerMajor' = 0
    /\ peerMinMinor' = 0
    /\ peerSide' = "none"
    /\ helloCount' = 0
    /\ minor' = 0
    /\ UNCHANGED <<wire, rescueDelivered, preHelloDelivered, badFrameDelivered, newToOld>>

Next ==
    \/ \E sd \in Sides, maj \in AppMajors, mmin \in AppMinMinors, mnr \in AppMinors, sz \in Sizes, tr \in BOOLEAN :
           QueueHello(sd, maj, mmin, mnr, sz, tr)
    \/ \E k \in MsgKinds, sz \in Sizes, tr \in BOOLEAN, res \in BOOLEAN, hdl \in BOOLEAN :
           QueueMsg(k, sz, tr, res, hdl)
    \/ \E res \in BOOLEAN : CoreSendInput(res, 1)
    \/ \E hdl \in BOOLEAN : CoreSendPaste(1, hdl)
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
    /\ minor \in 0..CoreMinor
    /\ newToOld \in BOOLEAN

VersionSafe ==
    (phase \in {"accepted", "ready"}) => (peerMajor = CoreMajor /\ peerMinMinor <= CoreMinor)

HandshakeFirst ==
    (~preHelloDelivered) /\ (helloCount <= 1)

RescueNeverDelivered == ~rescueDelivered

FramesBounded == ~badFrameDelivered

NewOnlyToNew == ~newToOld
=============================================================================
