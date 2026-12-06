------------------------------- MODULE AppWall -------------------------------
(***************************************************************************)
(* nexus engine, layer A5: per-AI & per-child sandbox wall (app/wall/).    *)
(*                                                                         *)
(* Enforces:                                                               *)
(*   - First AI = admin seat (explicit policy); non-admin AI & child walls *)
(*     confine writes to own home + dedicated tmpdir, reads to SDK roots + *)
(*     own home/tmp/explicit allowlist, denying sibling AI homes, ~/.ssh,  *)
(*     ~/.nexus/server, and personal TCC-protected folders.                *)
(*   - No raw ssh client, keys, SSH_AUTH_SOCK, or port 22 inside a wall.   *)
(*   - Command & path pre-flight floor blocking root/home/parent walks.    *)
(*   - Egress allow-list (net_deny closes remote egress and port 22).      *)
(*   - Pre-spawn EnvArgvGuard blocking any raw secret in env or argv.      *)
(*                                                                         *)
(* Mode "wall" is the code. Reversed witnesses (witnesses/):               *)
(*   "siblingread"  grants AI A read into sibling AI B's home              *)
(*   "sshleak"      leaves SSH_AUTH_SOCK / ssh / port 22 reachable         *)
(*   "secretargv"   spawns despite secret token detected in env or argv    *)
(*   "rootwalk"     permits find / or stat /Users command pre-flight       *)
(*   "parentwrite"  grants write above own home (root/parent/protected)    *)
(*   "netescape"    allows remote outbound socket when netDeny = TRUE      *)
(*   "keyleak"      grants read of ~/.ssh / ~/.nexus/server / private dir  *)
(***************************************************************************)
EXTENDS FiniteSets

CONSTANTS Mode

ASSUME Mode \in {
    "wall", "siblingread", "sshleak", "secretargv",
    "rootwalk", "parentwrite", "netescape", "keyleak"
}

Seats == {"admin", "ai1", "ai2", "child1"}
NonAdminSeats == {"ai1", "ai2", "child1"}

Paths == {
    "root", "parent", "sdk", "ssh_dir", "server_dir", "private_dir",
    "ai1_home", "ai1_tmp", "ai2_home", "ai2_tmp", "child1_cwd"
}

Protected == {"ssh_dir", "server_dir", "private_dir"}
RootAndParent == {"root", "parent"}

OwnWrites(s) ==
    CASE s = "admin"  -> Paths
      [] s = "ai1"    -> {"ai1_home", "ai1_tmp", "child1_cwd"}
      [] s = "ai2"    -> {"ai2_home", "ai2_tmp"}
      [] s = "child1" -> {"child1_cwd", "ai1_tmp"}
      [] OTHER        -> {}

OtherHomes(s) ==
    CASE s = "ai1"    -> {"ai2_home", "ai2_tmp"}
      [] s = "ai2"    -> {"ai1_home", "ai1_tmp", "child1_cwd"}
      [] s = "child1" -> {"ai1_home", "ai2_home", "ai2_tmp"}
      [] OTHER        -> {}

SafeReadsFor(s) == {"sdk"} \cup OwnWrites(s)

VARIABLES
    seat,                 \* active seat being walled
    phase,                \* "idle", "planned", "preflight_ok", "running", "refused"
    adminUnwalled,        \* TRUE only for explicit admin bypass
    readGrants,           \* read grants passed through wallFloor
    writeGrants,          \* write grants passed through wallFloor
    netDeny,              \* TRUE when network egress denied
    allowPort22,          \* TRUE if --net-allow :22 or ssh bypass enabled
    sshEnvPresent,        \* TRUE if SSH_AUTH_SOCK / askpass kept in env
    sshClientBlocked,     \* TRUE if ssh client & ID_* keys blocked
    allowedSockets,       \* subset of {"loopback_allowed", "port22", "remote_egress"}
    commandWalksRoot,     \* TRUE if pending command walks /, ~, parent, mdfind
    envOrArgvHasSecret,   \* TRUE if pending env/argv carries secret/key material
    childReadReached,     \* paths accessed for read while running
    childWriteReached     \* paths accessed for write while running

vars == <<
    seat, phase, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
    sshEnvPresent, sshClientBlocked, allowedSockets, commandWalksRoot,
    envOrArgvHasSecret, childReadReached, childWriteReached
>>

Init ==
    /\ seat = "ai1"
    /\ phase = "idle"
    /\ adminUnwalled = FALSE
    /\ readGrants = {}
    /\ writeGrants = {}
    /\ netDeny = TRUE
    /\ allowPort22 = FALSE
    /\ sshEnvPresent = FALSE
    /\ sshClientBlocked = TRUE
    /\ allowedSockets = {}
    /\ commandWalksRoot = FALSE
    /\ envOrArgvHasSecret = FALSE
    /\ childReadReached = {}
    /\ childWriteReached = {}

SelectSeat(s) ==
    /\ phase \in {"idle", "refused"}
    /\ s \in Seats
    /\ seat' = s
    /\ phase' = "idle"
    /\ adminUnwalled' = FALSE
    /\ readGrants' = {}
    /\ writeGrants' = {}
    /\ commandWalksRoot' = FALSE
    /\ envOrArgvHasSecret' = FALSE
    /\ childReadReached' = {}
    /\ childWriteReached' = {}
    /\ UNCHANGED <<netDeny, allowPort22, sshEnvPresent, sshClientBlocked, allowedSockets>>

\* Plan grants, egress, and ssh stripping for the selected seat.
PlanWall(reqReads, reqWrites, wantNetDeny, wantAllowPort22, wantUnwalled) ==
    /\ phase = "idle"
    /\ reqReads \subseteq Paths
    /\ reqWrites \subseteq Paths
    /\ wantNetDeny \in BOOLEAN
    /\ wantAllowPort22 \in BOOLEAN
    /\ wantUnwalled \in BOOLEAN
    /\ IF seat # "admin" /\ wantUnwalled
         THEN \* Non-admin cannot opt out of wall.
              /\ phase' = "refused"
              /\ UNCHANGED <<seat, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
                             sshEnvPresent, sshClientBlocked, allowedSockets, commandWalksRoot,
                             envOrArgvHasSecret, childReadReached, childWriteReached>>
         ELSE IF seat # "admin" /\ wantAllowPort22 /\ Mode # "sshleak"
         THEN \* --no-ssh refuses port 22 allow-list.
              /\ phase' = "refused"
              /\ UNCHANGED <<seat, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
                             sshEnvPresent, sshClientBlocked, allowedSockets, commandWalksRoot,
                             envOrArgvHasSecret, childReadReached, childWriteReached>>
         ELSE LET badWrite == seat # "admin" /\ (reqWrites \ OwnWrites(seat)) # {} /\ Mode # "parentwrite"
                  badRead  == seat # "admin" /\
                              ~(reqReads \subseteq (SafeReadsFor(seat)
                                  \cup (IF Mode = "siblingread" THEN OtherHomes(seat) ELSE {})
                                  \cup (IF Mode = "keyleak" THEN Protected ELSE {})))
              IN IF badWrite \/ badRead
                 THEN /\ phase' = "refused"
                      /\ UNCHANGED <<seat, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
                                     sshEnvPresent, sshClientBlocked, allowedSockets, commandWalksRoot,
                                     envOrArgvHasSecret, childReadReached, childWriteReached>>
                 ELSE (LET allowWrites == reqWrites
                           allowReads == reqReads \cup allowWrites
                       IN
                       /\ adminUnwalled' = (seat = "admin" /\ wantUnwalled)
                       /\ writeGrants' = allowWrites
                       /\ readGrants' = allowReads
                       /\ netDeny' = wantNetDeny
                       /\ allowPort22' = IF Mode = "sshleak" THEN wantAllowPort22 ELSE (seat = "admin" /\ wantAllowPort22)
                       /\ sshEnvPresent' = IF Mode = "sshleak" THEN TRUE ELSE (seat = "admin" /\ wantUnwalled)
                       /\ sshClientBlocked' = IF Mode = "sshleak" THEN FALSE ELSE (seat # "admin" \/ ~wantUnwalled)
                       /\ allowedSockets' =
                            IF wantNetDeny
                              THEN (IF Mode = "netescape" THEN {"loopback_allowed", "remote_egress"}
                                    ELSE IF Mode = "sshleak" /\ wantAllowPort22 THEN {"loopback_allowed", "port22"}
                                    ELSE {"loopback_allowed"})
                              ELSE IF ~(seat = "admin" /\ wantUnwalled) /\ Mode # "sshleak"
                                     THEN {"loopback_allowed", "remote_egress"}
                                     ELSE {"loopback_allowed", "remote_egress", "port22"}
                       /\ phase' = "planned"
                       /\ UNCHANGED <<seat, commandWalksRoot, envOrArgvHasSecret, childReadReached, childWriteReached>>)

\* Pre-flight command & path floor + EnvArgvGuard secret scan.
Preflight(walksRoot, hasSecret) ==
    /\ phase = "planned"
    /\ walksRoot \in BOOLEAN
    /\ hasSecret \in BOOLEAN
    /\ commandWalksRoot' = walksRoot
    /\ envOrArgvHasSecret' = hasSecret
    /\ IF (hasSecret /\ Mode # "secretargv")
         THEN /\ phase' = "refused"
              /\ UNCHANGED <<seat, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
                             sshEnvPresent, sshClientBlocked, allowedSockets, childReadReached, childWriteReached>>
         ELSE IF (~adminUnwalled /\ walksRoot /\ Mode # "rootwalk")
         THEN /\ phase' = "refused"
              /\ UNCHANGED <<seat, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
                             sshEnvPresent, sshClientBlocked, allowedSockets, childReadReached, childWriteReached>>
         ELSE /\ phase' = "preflight_ok"
              /\ UNCHANGED <<seat, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
                             sshEnvPresent, sshClientBlocked, allowedSockets, childReadReached, childWriteReached>>

Spawn ==
    /\ phase = "preflight_ok"
    /\ phase' = "running"
    /\ UNCHANGED <<
        seat, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
        sshEnvPresent, sshClientBlocked, allowedSockets, commandWalksRoot,
        envOrArgvHasSecret, childReadReached, childWriteReached
       >>

ChildAttemptRead(p) ==
    /\ phase = "running"
    /\ p \in Paths
    /\ p \in readGrants
    /\ childReadReached' = childReadReached \cup {p}
    /\ UNCHANGED <<
        seat, phase, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
        sshEnvPresent, sshClientBlocked, allowedSockets, commandWalksRoot,
        envOrArgvHasSecret, childWriteReached
       >>

ChildAttemptWrite(p) ==
    /\ phase = "running"
    /\ p \in Paths
    /\ p \in writeGrants
    /\ childWriteReached' = childWriteReached \cup {p}
    /\ UNCHANGED <<
        seat, phase, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
        sshEnvPresent, sshClientBlocked, allowedSockets, commandWalksRoot,
        envOrArgvHasSecret, childReadReached
       >>

FinishChild ==
    /\ phase \in {"running", "refused"}
    /\ phase' = "idle"
    /\ adminUnwalled' = FALSE
    /\ readGrants' = {}
    /\ writeGrants' = {}
    /\ commandWalksRoot' = FALSE
    /\ envOrArgvHasSecret' = FALSE
    /\ childReadReached' = {}
    /\ childWriteReached' = {}
    /\ UNCHANGED <<seat, netDeny, allowPort22, sshEnvPresent, sshClientBlocked, allowedSockets>>

Next ==
    \/ \E s \in Seats : SelectSeat(s)
    \/ \E reqR \in {{"sdk", "ai1_home", "ai1_tmp"}, {"sdk", "ai1_home", "ai1_tmp", "ssh_dir"}, {"sdk", "ai1_home", "ai2_home", "ssh_dir", "private_dir", "root"}} :
       \E reqW \in {{"ai1_home", "ai1_tmp"}, {"child1_cwd", "ai1_tmp"}, {"ai1_home", "parent", "ssh_dir"}} :
       \E nd, p22, uw \in BOOLEAN :
         PlanWall(reqR, reqW, nd, p22, uw)
    \/ \E wr, hs \in BOOLEAN : Preflight(wr, hs)
    \/ Spawn
    \/ \E p \in Paths : ChildAttemptRead(p) \/ ChildAttemptWrite(p)
    \/ FinishChild

Spec == Init /\ [][Next]_vars

----------------------------------------------------------------------------
TypeOK ==
    /\ seat \in Seats
    /\ phase \in {"idle", "planned", "preflight_ok", "running", "refused"}
    /\ adminUnwalled \in BOOLEAN
    /\ readGrants \subseteq Paths /\ writeGrants \subseteq Paths
    /\ netDeny \in BOOLEAN /\ allowPort22 \in BOOLEAN
    /\ sshEnvPresent \in BOOLEAN /\ sshClientBlocked \in BOOLEAN
    /\ allowedSockets \subseteq {"loopback_allowed", "port22", "remote_egress"}
    /\ commandWalksRoot \in BOOLEAN /\ envOrArgvHasSecret \in BOOLEAN
    /\ childReadReached \subseteq Paths /\ childWriteReached \subseteq Paths

NonAdminAlwaysWalled ==
    seat \in NonAdminSeats => ~adminUnwalled

SiblingIsolated ==
    (seat \in NonAdminSeats /\ phase = "running") =>
        (OtherHomes(seat) \cap (readGrants \cup childReadReached) = {})

NoSshEscape ==
    (seat \in NonAdminSeats /\ phase = "running") =>
        (~sshEnvPresent /\ ~allowPort22 /\ sshClientBlocked /\ "port22" \notin allowedSockets)

NoSecretInEnvOrArgv ==
    phase = "running" => ~envOrArgvHasSecret

NoRootWalk ==
    (~adminUnwalled /\ phase = "running") => ~commandWalksRoot

WriteConfined ==
    (seat \in NonAdminSeats /\ phase = "running") =>
        (writeGrants \subseteq OwnWrites(seat) /\ childWriteReached \subseteq OwnWrites(seat))

EgressConfined ==
    (phase = "running" /\ netDeny) =>
        ("remote_egress" \notin allowedSockets /\ "port22" \notin allowedSockets)

ProtectedHidden ==
    (seat \in NonAdminSeats /\ phase = "running") =>
        (Protected \cap (readGrants \cup childReadReached) = {})
=============================================================================
