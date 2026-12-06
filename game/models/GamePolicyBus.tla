---------------------------- MODULE GamePolicyBus ---------------------------
(***************************************************************************)
(* nexus game layers S2 (policy) and S4 (small tools):                     *)
(* Models child-wall subset invariant, owner-scoped _MAS key rule,         *)
(* marker-only roadmap prose preservation, quiet peer turns (peer-talk),   *)
(* and immutable cairn entry append semantics.                             *)
(*                                                                         *)
(* Mode "game" is the code. The 5 reversed witnesses (witnesses/):         *)
(*   "childwiden"     allows child subagent to widen parent wall           *)
(*   "wrongowner"     loads _MAS key outside owner=glenn & mas domain      *)
(*   "proseedit"      alters hand-written prose outside roadmap markers    *)
(*   "quietleak"      pings/surfaces quiet empty peer turn to human        *)
(*   "cairnoverwrite" overwrites existing cairn entry with different text  *)
(***************************************************************************)
EXTENDS Naturals

CONSTANTS Mode

ASSUME Mode \in {"game", "childwiden", "wrongowner", "proseedit", "quietleak", "cairnoverwrite"}

VARIABLES
    owner,            \* {"glenn", "patrick"}
    domain,           \* {"robot", "mas"}
    wantMas,          \* BOOLEAN
    childWidened,     \* sticky latch
    wrongOwnerKey,    \* sticky latch
    proseMutated,     \* sticky latch
    quietPeerLeaked,  \* sticky latch
    entryExists,      \* BOOLEAN: entry (s1, e1) present in cairn store
    entryDiff,        \* BOOLEAN: latest append attempted different words
    cairnConflict,    \* BOOLEAN: conflict returned on overwrite attempt
    cairnOverwritten  \* sticky latch

vars == <<owner, domain, wantMas, childWidened, wrongOwnerKey, proseMutated,
          quietPeerLeaked, entryExists, entryDiff, cairnConflict, cairnOverwritten>>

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
                 entryExists, entryDiff, cairnConflict, cairnOverwritten>>

ChildWall(widen) ==
    /\ widen \in BOOLEAN
    /\ IF widen /\ Mode = "childwiden"
       THEN childWidened' = TRUE
       ELSE UNCHANGED childWidened
    /\ UNCHANGED <<owner, domain, wantMas, wrongOwnerKey, proseMutated, quietPeerLeaked,
                 entryExists, entryDiff, cairnConflict, cairnOverwritten>>

RoadmapRender ==
    /\ IF Mode = "proseedit"
       THEN proseMutated' = TRUE
       ELSE UNCHANGED proseMutated
    /\ UNCHANGED <<owner, domain, wantMas, childWidened, wrongOwnerKey, quietPeerLeaked,
                 entryExists, entryDiff, cairnConflict, cairnOverwritten>>

PeerTurn(isPeer, hasQuestion, steered) ==
    /\ isPeer \in BOOLEAN /\ hasQuestion \in BOOLEAN /\ steered \in BOOLEAN
    /\ IF isPeer /\ ~hasQuestion /\ ~steered /\ Mode = "quietleak"
       THEN quietPeerLeaked' = TRUE
       ELSE UNCHANGED quietPeerLeaked
    /\ UNCHANGED <<owner, domain, wantMas, childWidened, wrongOwnerKey, proseMutated,
                 entryExists, entryDiff, cairnConflict, cairnOverwritten>>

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
    /\ UNCHANGED <<owner, domain, wantMas, childWidened, wrongOwnerKey, proseMutated, quietPeerLeaked>>

Next ==
    \/ \E own \in {"glenn", "patrick"}, dom \in {"robot", "mas"}, mas \in BOOLEAN : CredSsh(own, dom, mas)
    \/ \E w \in BOOLEAN : ChildWall(w)
    \/ RoadmapRender
    \/ \E p, q, st \in BOOLEAN : PeerTurn(p, q, st)
    \/ \E d \in BOOLEAN : CairnAppend(d)

Spec == Init /\ [][Next]_vars

ChildWallBounded == ~childWidened
OwnerScopedCreds == ~wrongOwnerKey
RoadmapProseIntact == ~proseMutated
QuietPeerTurn == ~quietPeerLeaked
CairnAppendImmutable == ~cairnOverwritten /\ ((entryExists /\ entryDiff) => cairnConflict)
=============================================================================
