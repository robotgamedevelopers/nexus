-------------------------- MODULE SecretsExecSource --------------------------
(***************************************************************************)
(* Where nexus_secrets exec takes each value it hands a command            *)
(* (tools/secrets/store_exec.go, main.go exec; docs/secrets.md).           *)
(*                                                                         *)
(* An AI (the admin, or one granted secrets.exec) asks exec to run a       *)
(* command with a set of names. Each name is taken from the server         *)
(* login's store when the store holds it, else from the calling AI's own   *)
(* vault (vault/<AI>/<account>, the one /secrets set writes), else the     *)
(* call is refused whole and nothing runs. The vault is asked only for     *)
(* the names the store lacks. The command prints any of the values it      *)
(* was handed; what comes back to the AI has every handed value replaced   *)
(* by its name, whichever source it came from.                             *)
(*                                                                         *)
(* A value is <<source, name>>: "store", or the AI whose vault holds it.   *)
(* Store and vault contents are chosen at Init (every combination); the    *)
(* model checks every call any AI can make against them.                   *)
(*                                                                         *)
(* Reversed witnesses (models/witnesses/WSecExec...): any AI's vault read  *)
(* (OwnVaultOnly), the vault before the store (StoreFirst), a vault value  *)
(* left out of the redaction (NoValueReturned), the vault asked for a name *)
(* the store holds (VaultAskedOnlyForLacked). WSecExecVaultReached is the  *)
(* positive witness: the vault source is reached.                          *)
(***************************************************************************)
EXTENDS FiniteSets

CONSTANTS AIs, Names

ASSUME AIs # {} /\ Names # {} /\ "store" \notin AIs

VARIABLES
    storeHas,   \* the names the server login's store holds
    vaultHas,   \* vaultHas[a]: the names AI a's own vault holds
    caller,     \* the AI whose call is in flight, or "none"
    asked,      \* the names the vault was asked for in this call
    handed,     \* name -> value, the command's environment ([n \in {} |-> 0] when nothing ran)
    outcome,    \* "idle", "ran" or "refused"
    returned    \* the values in what came back to the AI (after redaction)

vars == <<storeHas, vaultHas, caller, asked, handed, outcome, returned>>

Val(src, n) == <<src, n>>
AllValues == {Val(s, n) : s \in {"store"} \cup AIs, n \in Names}
Range(f) == {f[x] : x \in DOMAIN f}
Nothing == [n \in {} |-> Val("store", n)]

TypeOK ==
    /\ storeHas \subseteq Names
    /\ vaultHas \in [AIs -> SUBSET Names]
    /\ caller \in AIs \cup {"none"}
    /\ asked \subseteq Names
    /\ DOMAIN handed \subseteq Names /\ Range(handed) \subseteq AllValues
    /\ outcome \in {"idle", "ran", "refused"}
    /\ returned \subseteq AllValues

Init ==
    /\ storeHas \in SUBSET Names
    /\ vaultHas \in [AIs -> SUBSET Names]
    /\ caller = "none" /\ asked = {} /\ handed = Nothing /\ outcome = "idle" /\ returned = {}

(* The real resolution: the store, then the caller's own vault, asked only for what the store lacks. *)
Lacked(want) == want \ storeHas
Resolve(a, n) ==
    IF n \in storeHas THEN {Val("store", n)}
    ELSE IF n \in vaultHas[a] THEN {Val(a, n)}
    ELSE {}

(* The real redaction: every handed value, whatever its source (redact over the map exec handed). *)
Redact(printed, h) == printed \ Range(h)

ExecWith(Res(_, _), Ask(_), Red(_, _), a, want) ==
    /\ outcome = "idle"
    /\ caller' = a
    /\ asked' = Ask(want)
    /\ IF \A n \in want : Res(a, n) # {}
       THEN \E h \in [want -> AllValues] :
              /\ \A n \in want : h[n] \in Res(a, n)
              /\ handed' = h
              /\ outcome' = "ran"
              /\ \E printed \in SUBSET Range(h) : returned' = Red(printed, h)
       ELSE /\ handed' = Nothing /\ outcome' = "refused" /\ returned' = {}
    /\ UNCHANGED <<storeHas, vaultHas>>

Done ==
    /\ outcome # "idle"
    /\ caller' = "none" /\ asked' = {} /\ handed' = Nothing /\ outcome' = "idle" /\ returned' = {}
    /\ UNCHANGED <<storeHas, vaultHas>>

NextWith(Res(_, _), Ask(_), Red(_, _)) ==
    \/ \E a \in AIs, want \in SUBSET Names \ {{}} : ExecWith(Res, Ask, Red, a, want)
    \/ Done

Next == NextWith(Resolve, Lacked, Redact)
Spec == Init /\ [][Next]_vars

(* A command gets a value only from the store or the calling AI's own vault. *)
OwnVaultOnly == \A n \in DOMAIN handed : handed[n][1] \in {"store", caller}
(* A name the store holds is always the store's value. *)
StoreFirst == \A n \in DOMAIN handed : n \in storeHas => handed[n][1] = "store"
(* No value, of either source, comes back to the AI. *)
NoValueReturned == returned = {}
(* The vault is asked only for names the store lacks. *)
VaultAskedOnlyForLacked == asked \cap storeHas = {}
(* A refused call hands nothing; a run hands every name asked for. *)
AllOrNothing == outcome # "ran" => handed = Nothing

(* Reachability: false once a vault value is handed. TLC must report it violated (WSecExecVaultReached). *)
VaultNeverHanded == \A n \in DOMAIN handed : handed[n][1] = "store"
=============================================================================
