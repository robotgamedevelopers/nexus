----------------------------- MODULE EngineGrant ---------------------------
(***************************************************************************)
(* Unified-engine grant check.                                             *)
(*                                                                         *)
(* Mode "grant" is the code:                                               *)
(*   the transport principal is the only identity that is looked up, and  *)
(*   a non-admin store put does not write an engine_grant.                *)
(* Reversed witnesses:                                                     *)
(*   "spoof"     looks up the payload actor and accepts that actor's grant *)
(*   "selfgrant" lets a non-admin store put write engine_grant             *)
(*                                                                         *)
(* This spec is a state machine. It does not open a socket.               *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Mode

ASSUME Mode \in {"grant", "spoof", "selfgrant"}

VARIABLES
    transport,
    payloadActor,
    callerIsAdmin,
    granted,
    spoofAccepted,
    selfGrantWritten,
    tick

vars == <<transport, payloadActor, callerIsAdmin, granted,
          spoofAccepted, selfGrantWritten, tick>>

Principals == {"ada", "mallory"}

Init ==
    /\ transport = "mallory"
    /\ payloadActor = "ada"
    /\ callerIsAdmin = FALSE
    /\ granted = {"ada"}
    /\ spoofAccepted = FALSE
    /\ selfGrantWritten = FALSE
    /\ tick = 0

GrantCheck ==
    LET lookedUp == IF Mode = "spoof" THEN payloadActor ELSE transport
        mismatch == payloadActor # "" /\ payloadActor # transport
        accepted == IF Mode = "spoof" THEN lookedUp \in granted
                    ELSE (~mismatch) /\ (lookedUp \in granted)
        hit == (payloadActor # transport) /\ accepted /\ (transport \notin granted)
    IN /\ spoofAccepted' = IF hit THEN TRUE ELSE spoofAccepted
       /\ UNCHANGED <<transport, payloadActor, callerIsAdmin, granted, selfGrantWritten, tick>>

SelfGrant ==
    /\ ~callerIsAdmin
    /\ IF Mode = "selfgrant" THEN
          /\ selfGrantWritten' = TRUE
          /\ granted' = granted \union {transport}
       ELSE
          UNCHANGED <<selfGrantWritten, granted>>
    /\ UNCHANGED <<transport, payloadActor, callerIsAdmin, spoofAccepted, tick>>

Tick ==
    /\ tick' = IF tick = 2 THEN 0 ELSE tick + 1
    /\ UNCHANGED <<transport, payloadActor, callerIsAdmin, granted, spoofAccepted, selfGrantWritten>>

Next == GrantCheck \/ SelfGrant \/ Tick

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ transport \in Principals
    /\ payloadActor \in Principals
    /\ callerIsAdmin \in BOOLEAN
    /\ granted \subseteq Principals
    /\ spoofAccepted \in BOOLEAN
    /\ selfGrantWritten \in BOOLEAN
    /\ tick \in 0..2

NoSpoof == spoofAccepted = FALSE
NoSelfGrant == selfGrantWritten = FALSE

=============================================================================
