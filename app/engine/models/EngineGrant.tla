----------------------------- MODULE EngineGrant ---------------------------
(***************************************************************************)
(* Unified-engine grant and raw-store boundary check.                      *)
(*                                                                         *)
(* Mode "grant" is the code:                                               *)
(*   - the transport principal is the only identity that is looked up;     *)
(*   - a non-admin store put does not write an engine_grant;               *)
(*   - raw store.put / store.get accept only the configured owner and only *)
(*     allow-listed user.* kinds.                                          *)
(* Reversed witnesses:                                                     *)
(*   "spoof"     looks up the payload actor and accepts that actor's grant *)
(*   "selfgrant" lets a non-admin store put write engine_grant             *)
(*   "denylist"  enforces owner check, but uses old short kind deny-list   *)
(*   "nonowner"  enforces user.* kinds but lets non-owner seats use store  *)
(*                                                                         *)
(* This spec is a state machine. It does not open a socket.               *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Mode

ASSUME Mode \in {"grant", "spoof", "selfgrant", "denylist", "nonowner"}

Owner == "pat"
Principals == {"pat", "ada", "mallory"}

AllowedUserKinds == {"user.notes"}
OldDenyKinds == {"engine_grant", "roster"}
OpenInternalKinds == {"driver_session", "sprint", "fleet_machine", "bus.msg", "client.ui_layer"}
MalformedUserKinds == {"user.", "user..escape", "user.Notes", "user.bad/slash", "user.-dash", "USER.notes", "user.over64"}
StoreKinds == AllowedUserKinds \union OldDenyKinds \union OpenInternalKinds \union {"kv"} \union MalformedUserKinds

VARIABLES
    transport,
    payloadActor,
    callerIsAdmin,
    granted,
    spoofAccepted,
    selfGrantWritten,
    lastStoreCaller,
    lastStoreKind,
    lastStoreAllowed,
    storeBreach,
    tick

vars == <<transport, payloadActor, callerIsAdmin, granted,
          spoofAccepted, selfGrantWritten,
          lastStoreCaller, lastStoreKind, lastStoreAllowed, storeBreach,
          tick>>

Init ==
    /\ transport = "mallory"
    /\ payloadActor = "ada"
    /\ callerIsAdmin = FALSE
    /\ granted = {"ada"}
    /\ spoofAccepted = FALSE
    /\ selfGrantWritten = FALSE
    /\ lastStoreCaller = "pat"
    /\ lastStoreKind = "user.notes"
    /\ lastStoreAllowed = FALSE
    /\ storeBreach = FALSE
    /\ tick = 0

GrantCheck ==
    LET lookedUp == IF Mode = "spoof" THEN payloadActor ELSE transport
        mismatch == payloadActor # "" /\ payloadActor # transport
        accepted == IF Mode = "spoof" THEN lookedUp \in granted
                    ELSE (~mismatch) /\ (lookedUp \in granted)
        hit == (payloadActor # transport) /\ accepted /\ (transport \notin granted)
    IN /\ spoofAccepted' = IF hit THEN TRUE ELSE spoofAccepted
       /\ UNCHANGED <<transport, payloadActor, callerIsAdmin, granted, selfGrantWritten,
                      lastStoreCaller, lastStoreKind, lastStoreAllowed, storeBreach, tick>>

SelfGrant ==
    /\ ~callerIsAdmin
    /\ IF Mode = "selfgrant" THEN
          /\ selfGrantWritten' = TRUE
          /\ granted' = granted \union {transport}
       ELSE
          UNCHANGED <<selfGrantWritten, granted>>
    /\ UNCHANGED <<transport, payloadActor, callerIsAdmin, spoofAccepted,
                   lastStoreCaller, lastStoreKind, lastStoreAllowed, storeBreach, tick>>

StoreAccess(caller, kind) ==
    LET ownerOk == IF Mode = "nonowner" THEN caller \in Principals
                   ELSE caller = Owner
        kindOk  == IF Mode = "denylist" THEN kind \notin OldDenyKinds
                   ELSE kind \in AllowedUserKinds
        allowed == ownerOk /\ kindOk
        breach  == allowed /\ ~(caller = Owner /\ kind \in AllowedUserKinds)
    IN /\ lastStoreCaller' = caller
       /\ lastStoreKind' = kind
       /\ lastStoreAllowed' = allowed
       /\ storeBreach' = IF breach THEN TRUE ELSE storeBreach
       /\ UNCHANGED <<transport, payloadActor, callerIsAdmin, granted,
                      spoofAccepted, selfGrantWritten, tick>>

Tick ==
    /\ tick' = IF tick = 2 THEN 0 ELSE tick + 1
    /\ UNCHANGED <<transport, payloadActor, callerIsAdmin, granted,
                   spoofAccepted, selfGrantWritten,
                   lastStoreCaller, lastStoreKind, lastStoreAllowed, storeBreach>>

Next ==
    \/ GrantCheck
    \/ SelfGrant
    \/ \E c \in Principals, k \in StoreKinds : StoreAccess(c, k)
    \/ Tick

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ transport \in Principals
    /\ payloadActor \in Principals
    /\ callerIsAdmin \in BOOLEAN
    /\ granted \subseteq Principals
    /\ spoofAccepted \in BOOLEAN
    /\ selfGrantWritten \in BOOLEAN
    /\ lastStoreCaller \in Principals
    /\ lastStoreKind \in StoreKinds
    /\ lastStoreAllowed \in BOOLEAN
    /\ storeBreach \in BOOLEAN
    /\ tick \in 0..2

NoSpoof == spoofAccepted = FALSE
NoSelfGrant == selfGrantWritten = FALSE
StoreAllowListOnly == storeBreach = FALSE

=============================================================================
