---------------------------- MODULE GamePolicyBus ---------------------------
(***************************************************************************)
(* nexus scripting layers S2 (policy) and S4 (small tools):                     *)
(* Models child-wall subset invariant, owner-scoped _MAS key rule,         *)
(* marker-only roadmap prose preservation, quiet peer turns (peer-talk),   *)
(* immutable cairn entry append, and R241 masked secrets.set. The runner   *)
(* op "session_open" refuses unknown tool nexus_session_open. SessionOpen  *)
(* keeps focus in Mode=game; "stealfocus" is the reversed witness.         *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Mode

ASSUME Mode \in {"game", "childwiden", "wrongowner", "proseedit", "quietleak",
                 "cairnoverwrite", "rawsecretset", "stealfocus"}

VARIABLES
    owner,
    domain,
    wantMas,
    childWidened,
    wrongOwnerKey,
    proseMutated,
    quietPeerLeaked,
    entryExists,
    entryDiff,
    cairnConflict,
    cairnOverwritten,
    rawSecretLeaked,
    sessionFocusStolen

vars == <<owner, domain, wantMas, childWidened, wrongOwnerKey, proseMutated,
          quietPeerLeaked, entryExists, entryDiff, cairnConflict, cairnOverwritten,
          rawSecretLeaked, sessionFocusStolen>>

Init ==
    /\ owner = "glenn"
    /\ domain = "robot"
    /\ wantMas = FALSE
    /\ childWidened = FALSE
    /\ wrongOwnerKey = FALSE
    /\ proseMutated = FALSE
    /\ quietPeerLeaked = FALSE
    /\ entryExists = FALSE
    /\ entryDiff = FALSE
    /\ cairnConflict = FALSE
    /\ cairnOverwritten = FALSE
    /\ rawSecretLeaked = FALSE
    /\ sessionFocusStolen = FALSE

CredSsh(own, dom, mas) ==
    /\ own \in {"glenn", "patrick"}
    /\ dom \in {"robot", "mas"}
    /\ mas \in BOOLEAN
    /\ owner' = own
    /\ domain' = dom
    /\ wantMas' = mas
    /\ LET masAllowed == (own = "glenn" /\ dom = "mas") IN
       IF mas /\ ~masAllowed /\ Mode = "wrongowner"
       THEN wrongOwnerKey' = TRUE
       ELSE UNCHANGED wrongOwnerKey
    /\ UNCHANGED <<childWidened, proseMutated, quietPeerLeaked,
                 entryExists, entryDiff, cairnConflict, cairnOverwritten,
                 rawSecretLeaked, sessionFocusStolen>>

ChildWall(widen) ==
    /\ widen \in BOOLEAN
    /\ IF widen /\ Mode = "childwiden"
       THEN childWidened' = TRUE
       ELSE UNCHANGED childWidened
    /\ UNCHANGED <<owner, domain, wantMas, wrongOwnerKey, proseMutated, quietPeerLeaked,
                 entryExists, entryDiff, cairnConflict, cairnOverwritten,
                 rawSecretLeaked, sessionFocusStolen>>

RoadmapRender ==
    /\ IF Mode = "proseedit"
       THEN proseMutated' = TRUE
       ELSE UNCHANGED proseMutated
    /\ UNCHANGED <<owner, domain, wantMas, childWidened, wrongOwnerKey, quietPeerLeaked,
                 entryExists, entryDiff, cairnConflict, cairnOverwritten,
                 rawSecretLeaked, sessionFocusStolen>>

PeerTurn(isPeer, hasQuestion, steered) ==
    /\ isPeer \in BOOLEAN /\ hasQuestion \in BOOLEAN /\ steered \in BOOLEAN
    /\ IF isPeer /\ ~hasQuestion /\ ~steered /\ Mode = "quietleak"
       THEN quietPeerLeaked' = TRUE
       ELSE UNCHANGED quietPeerLeaked
    /\ UNCHANGED <<owner, domain, wantMas, childWidened, wrongOwnerKey, proseMutated,
                 entryExists, entryDiff, cairnConflict, cairnOverwritten,
                 rawSecretLeaked, sessionFocusStolen>>

CairnAppend(diff) ==
    /\ diff \in BOOLEAN
    /\ IF ~entryExists THEN
          /\ entryExists' = TRUE
          /\ entryDiff' = FALSE
          /\ cairnConflict' = FALSE
          /\ UNCHANGED cairnOverwritten
       ELSE IF diff THEN
          /\ entryExists' = TRUE
          /\ entryDiff' = TRUE
          /\ IF Mode = "cairnoverwrite" THEN
                /\ cairnConflict' = FALSE
                /\ cairnOverwritten' = TRUE
             ELSE
                /\ cairnConflict' = TRUE
                /\ UNCHANGED cairnOverwritten
       ELSE
          /\ entryExists' = TRUE
          /\ entryDiff' = FALSE
          /\ cairnConflict' = FALSE
          /\ UNCHANGED cairnOverwritten
    /\ UNCHANGED <<owner, domain, wantMas, childWidened, wrongOwnerKey, proseMutated,
                 quietPeerLeaked, rawSecretLeaked, sessionFocusStolen>>

SecretsSet(isChild, hasRawArg) ==
    /\ isChild \in BOOLEAN /\ hasRawArg \in BOOLEAN
    /\ IF (isChild \/ hasRawArg) /\ Mode = "rawsecretset"
       THEN rawSecretLeaked' = TRUE
       ELSE UNCHANGED rawSecretLeaked
    /\ UNCHANGED <<owner, domain, wantMas, childWidened, wrongOwnerKey, proseMutated,
                 quietPeerLeaked, entryExists, entryDiff, cairnConflict, cairnOverwritten,
                 sessionFocusStolen>>

SessionOpen(isChild, wantSteal) ==
    /\ isChild \in BOOLEAN /\ wantSteal \in BOOLEAN
    /\ IF (isChild \/ wantSteal) /\ Mode = "stealfocus"
       THEN sessionFocusStolen' = TRUE
       ELSE UNCHANGED sessionFocusStolen
    /\ UNCHANGED <<owner, domain, wantMas, childWidened, wrongOwnerKey, proseMutated,
                 quietPeerLeaked, entryExists, entryDiff, cairnConflict, cairnOverwritten,
                 rawSecretLeaked>>

Next ==
    \/ \E own \in {"glenn", "patrick"}, dom \in {"robot", "mas"}, mas \in BOOLEAN : CredSsh(own, dom, mas)
    \/ \E w \in BOOLEAN : ChildWall(w)
    \/ RoadmapRender
    \/ \E p, q, st \in BOOLEAN : PeerTurn(p, q, st)
    \/ \E d \in BOOLEAN : CairnAppend(d)
    \/ \E ch, raw \in BOOLEAN : SecretsSet(ch, raw)
    \/ \E ch, sf \in BOOLEAN : SessionOpen(ch, sf)

Spec == Init /\ [][Next]_vars

ChildWallBounded == ~childWidened
OwnerScopedCreds == ~wrongOwnerKey
RoadmapProseIntact == ~proseMutated
QuietPeerTurn == ~quietPeerLeaked
CairnAppendImmutable == ~cairnOverwritten /\ ((entryExists /\ entryDiff) => cairnConflict)
SecretsSetSafe == ~rawSecretLeaked
SessionOpenSafe == ~sessionFocusStolen
=============================================================================
