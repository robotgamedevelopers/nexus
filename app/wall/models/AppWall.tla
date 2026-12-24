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
(*   "driverdark"   a walled driver (net_deny) gets no provider egress:    *)
(*                  its first HTTPS call fails (PR #1270, second read)     *)
(*   "egressany"    a driver's provider egress opens all remote egress,    *)
(*                  not only its net_tcp ports (443)                       *)
(*                                                                         *)
(* A walled driver (RequestProvider) keeps net_deny and gains outbound TCP *)
(* on its net_tcp ports to any host ("egress_443") plus the resolver       *)
(* ("dns_udp"): v1's --net-tcp 443; never port 22, never all egress.      *)
(***************************************************************************)
EXTENDS FiniteSets

CONSTANTS Mode

ASSUME Mode \in {
    "wall", "siblingread", "sshleak", "secretargv",
    "rootwalk", "parentwrite", "netescape", "keyleak",
    "driverdark", "egressany", "nesteddeny", "crossseatharness"
}

Seats == {"admin", "ai1", "ai2", "child1"}
NonAdminSeats == {"ai1", "ai2", "child1"}

Paths == {
    "root", "parent", "sdk", "ssh_dir", "server_dir", "private_dir",
    "ai1_home", "ai1_tmp", "ai2_home", "ai2_tmp", "child1_cwd",
    "server_harness_ai1", "server_harness_ai2", "server_harness_denied", "server_builds"
}

Protected == {"ssh_dir", "server_dir", "private_dir", "server_harness_denied"}
RootAndParent == {"root", "parent"}

OwnWrites(s) ==
    CASE s = "admin"  -> Paths
      [] s = "ai1"    -> {"ai1_home", "ai1_tmp", "child1_cwd", "server_harness_ai1"}
      [] s = "ai2"    -> {"ai2_home", "ai2_tmp", "server_harness_ai2"}
      [] s = "child1" -> {"child1_cwd", "ai1_tmp"}
      [] OTHER        -> {}

OtherHomes(s) ==
    CASE s = "ai1"    -> {"ai2_home", "ai2_tmp", "server_harness_ai2"}
      [] s = "ai2"    -> {"ai1_home", "ai1_tmp", "child1_cwd", "server_harness_ai1"}
      [] s = "child1" -> {"ai1_home", "ai2_home", "ai2_tmp", "server_harness_ai1", "server_harness_ai2"}
      [] OTHER        -> {}

SafeReadsFor(s) == (IF s \in NonAdminSeats THEN {"sdk", "server_builds"} ELSE {"sdk"}) \cup OwnWrites(s)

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
    childWriteReached,    \* paths accessed for write while running
    wantsProvider         \* TRUE when the walled child is a driver that must reach its provider

vars == <<
    seat, phase, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
    sshEnvPresent, sshClientBlocked, allowedSockets, commandWalksRoot,
    envOrArgvHasSecret, childReadReached, childWriteReached, wantsProvider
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
    /\ wantsProvider = FALSE

SelectSeat(s) ==
    /\ UNCHANGED wantsProvider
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
         ELSE LET ownHarn == CASE seat = "ai1" -> "server_harness_ai1"
                               [] seat = "ai2" -> "server_harness_ai2"
                               [] OTHER        -> ""
                  otherHarn == CASE seat = "ai1"    -> {"server_harness_ai2"}
                                 [] seat = "ai2"    -> {"server_harness_ai1"}
                                 [] seat = "child1" -> {"server_harness_ai1", "server_harness_ai2"}
                                 [] OTHER           -> {}
                  allowedW == OwnWrites(seat)
                              \cup (IF Mode = "nesteddeny" /\ ownHarn # "" /\ ownHarn \in reqWrites
                                      THEN {"server_harness_denied"} ELSE {})
                              \cup (IF Mode = "crossseatharness" THEN otherHarn ELSE {})
                  badWrite == seat # "admin" /\ (reqWrites \ allowedW) # {} /\ Mode # "parentwrite"
                  badRead  == seat # "admin" /\
                              ~(reqReads \subseteq (SafeReadsFor(seat)
                                  \cup (IF Mode = "siblingread" THEN OtherHomes(seat) ELSE {})
                                  \cup (IF Mode = "keyleak" THEN Protected ELSE {})
                                  \cup (IF Mode = "nesteddeny" /\ ownHarn # "" /\ ownHarn \in reqReads
                                          THEN {"server_harness_denied"} ELSE {})
                                  \cup (IF Mode = "crossseatharness" THEN otherHarn ELSE {})))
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
                       /\ wantsProvider' = FALSE
                       /\ UNCHANGED <<seat, commandWalksRoot, envOrArgvHasSecret, childReadReached, childWriteReached>>)
    \* A refused plan leaves the driver flag as it was (TLC reads phase' here, after the IF has set it).
    /\ phase' = "refused" => UNCHANGED wantsProvider

\* Pre-flight command & path floor + EnvArgvGuard secret scan.
Preflight(walksRoot, hasSecret) ==
    /\ UNCHANGED wantsProvider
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
    /\ UNCHANGED wantsProvider
    /\ phase = "preflight_ok"
    /\ phase' = "running"
    /\ UNCHANGED <<
        seat, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
        sshEnvPresent, sshClientBlocked, allowedSockets, commandWalksRoot,
        envOrArgvHasSecret, childReadReached, childWriteReached
       >>

ChildAttemptRead(p) ==
    /\ UNCHANGED wantsProvider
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
    /\ UNCHANGED wantsProvider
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
    /\ UNCHANGED wantsProvider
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

\* The engine's wrap_driver: a walled driver keeps net_deny and gets outbound TCP on the session's net_tcp
\* ports (443 by default) to any host, plus UDP for the resolver; the wall plan is otherwise unchanged.
\* It comes after the plan is made, before the child runs (the walk binds it after build_plan, from the kernel plan's
\* connect ports and seccomp program).
RequestProvider ==
    /\ phase \in {"planned", "preflight_ok"}
    /\ netDeny
    /\ ~wantsProvider
    /\ wantsProvider' = TRUE
    /\ allowedSockets' = allowedSockets \cup
         (CASE Mode = "driverdark" -> {}
            [] Mode = "egressany"  -> {"egress_443", "dns_udp", "remote_egress"}
            [] OTHER               -> {"egress_443", "dns_udp"})
    /\ UNCHANGED <<
        seat, phase, adminUnwalled, readGrants, writeGrants, netDeny, allowPort22,
        sshEnvPresent, sshClientBlocked, commandWalksRoot, envOrArgvHasSecret,
        childReadReached, childWriteReached
       >>

Next ==
    \/ \E s \in Seats : SelectSeat(s)
    \/ RequestProvider
    \/ \E reqR \in {
           {"sdk", "ai1_home", "ai1_tmp"},
           {"sdk", "ai2_home", "ai2_tmp"},
           {"sdk", "ai1_home", "ai1_tmp", "ssh_dir"},
           {"sdk", "ai1_home", "ai2_home", "ssh_dir", "private_dir", "root"},
           {"sdk", "ai1_home", "ai1_tmp", "server_harness_ai1", "server_builds"},
           {"sdk", "ai2_home", "ai2_tmp", "server_harness_ai2", "server_builds"},
           {"sdk", "ai1_home", "ai1_tmp", "server_harness_ai1", "server_harness_denied"},
           {"sdk", "ai1_home", "ai1_tmp", "server_harness_ai2"}
       } :
       \E reqW \in {
           {"ai1_home", "ai1_tmp"},
           {"ai2_home", "ai2_tmp"},
           {"ai1_home", "ai1_tmp", "server_harness_ai1"},
           {"ai2_home", "ai2_tmp", "server_harness_ai2"},
           {"ai1_home", "ai1_tmp", "server_builds"},
           {"child1_cwd", "ai1_tmp"},
           {"ai1_home", "parent", "ssh_dir"}
       } :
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
    /\ allowedSockets \subseteq {"loopback_allowed", "port22", "remote_egress", "egress_443", "dns_udp"}
    /\ wantsProvider \in BOOLEAN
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

\* A walled driver reaches its provider over HTTPS (v1's --net-tcp 443), and nothing wider: EgressConfined
\* still holds, since port-confined egress is not "remote_egress".
ProviderReachable ==
    (phase = "running" /\ wantsProvider) => {"egress_443", "dns_udp"} \subseteq allowedSockets

ProtectedHidden ==
    (seat \in NonAdminSeats /\ phase = "running") =>
        (Protected \cap (readGrants \cup childReadReached) = {})
=============================================================================
