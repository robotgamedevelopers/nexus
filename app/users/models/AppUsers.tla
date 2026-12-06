------------------------------ MODULE AppUsers ------------------------------
(***************************************************************************)
(* nexus engine, layer A4: per-AI Unix users (app/users/).                 *)
(*                                                                         *)
(* Models:                                                                 *)
(*   - First AI = admin_glenn (runs as host owner UID with audit); every   *)
(*     other AI on same or shared owner gets its own unprivileged Unix uid *)
(*     in 451..499, private gid == uid, supplementary group nexus-ai 450,  *)
(*     never root / owner / privileged groups (wheel/sudo/docker), and     *)
(*     0700 O_NOFOLLOW home/tmp directories.                               *)
(*   - Privileged drop order: setgroups -> setgid -> setuid -> verify      *)
(*     setuid(0) fails permanently before entering A5 Wall.                *)
(*                                                                         *)
(* Fault = "none" is the real code. Reversed witnesses (witnesses/):       *)
(*   "nonadminasowner" launches non-admin AI under host owner UID          *)
(*   "setuidorder"     drops UID before clearing supplementary groups/GID  *)
(*   "regainroot"      fails to clear saved-set-UID permanently            *)
(*   "privuid"         accepts UID 0 / <400 / owner UID for AI user        *)
(*   "sharedhomeread"  leaves AI home mode wider than 0700 (0755)          *)
(*   "sudoergroup"     places a non-admin AI in wheel/sudo/docker          *)
(***************************************************************************)
EXTENDS FiniteSets

CONSTANTS Fault

ASSUME Fault \in {
    "none", "nonadminasowner", "setuidorder", "regainroot",
    "privuid", "sharedhomeread", "sudoergroup"
}

Seats == {"admin_glenn", "ai_emma", "ai_stella", "ai_patrick"}
IsAdmin(s) == s = "admin_glenn"
SeatOwner(s) == IF s = "ai_patrick" THEN "patrick" ELSE "glenn"

Uids == {"none", "root_0", "priv_100", "owner_501", "uid_451", "uid_452", "uid_453"}
UnprivAiUids == {"uid_451", "uid_452", "uid_453"}

Groups == {"nexus_ai_450", "wheel", "sudo", "docker"}
PrivGroups == {"wheel", "sudo", "docker"}
Modes == {"none", "0700", "0755"}

VARIABLES
    seat,
    phase,
    uidMap,
    groupsMap,
    homeMode,
    homeOwner,
    procUid,
    procEuid,
    procSuid,
    procGid,
    procSupGroups,
    adminAudited,
    wallReady,
    siblingReads

vars == <<
    seat, phase, uidMap, groupsMap, homeMode, homeOwner,
    procUid, procEuid, procSuid, procGid, procSupGroups,
    adminAudited, wallReady, siblingReads
>>

Init ==
    /\ seat = "admin_glenn"
    /\ phase = "idle"
    /\ uidMap = [s \in Seats |-> "none"]
    /\ groupsMap = [s \in Seats |-> {}]
    /\ homeMode = [s \in Seats |-> "none"]
    /\ homeOwner = [s \in Seats |-> "none"]
    /\ procUid = "owner_501"
    /\ procEuid = "owner_501"
    /\ procSuid = "owner_501"
    /\ procGid = "owner_501"
    /\ procSupGroups = {"nexus_ai_450"}
    /\ adminAudited = FALSE
    /\ wallReady = FALSE
    /\ siblingReads = {}

SelectSeat(s) ==
    /\ phase \in {"idle", "refused"}
    /\ s \in Seats
    /\ seat' = s
    /\ phase' = "idle"
    /\ procUid' = "owner_501"
    /\ procEuid' = "owner_501"
    /\ procSuid' = "owner_501"
    /\ procGid' = "owner_501"
    /\ procSupGroups' = {"nexus_ai_450"}
    /\ adminAudited' = FALSE
    /\ wallReady' = FALSE
    /\ siblingReads' = {}
    /\ UNCHANGED <<uidMap, groupsMap, homeMode, homeOwner>>

EnsureUser(reqUid, reqGroups, reqMode, symlinkHome) ==
    /\ phase = "idle"
    /\ reqUid \in Uids \ {"none"}
    /\ reqGroups \subseteq Groups
    /\ reqMode \in {"0700", "0755"}
    /\ symlinkHome \in BOOLEAN
    /\ IF IsAdmin(seat)
         THEN /\ phase' = "refused"
              /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner,
                             procUid, procEuid, procSuid, procGid, procSupGroups,
                             adminAudited, wallReady, siblingReads>>
         ELSE LET badSymlink == symlinkHome
                  badUid == (reqUid \notin UnprivAiUids) \/ (\E o \in Seats \ {seat} : uidMap[o] = reqUid)
                  badGroup == ((reqGroups \cap PrivGroups) # {}) \/ ("nexus_ai_450" \notin reqGroups)
                  badMode == (reqMode # "0700")
                  refuse == \/ badSymlink
                            \/ (badUid /\ Fault # "privuid")
                            \/ (badGroup /\ Fault # "sudoergroup")
                            \/ (badMode /\ Fault # "sharedhomeread")
              IN IF refuse
                   THEN /\ phase' = "refused"
                        /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner,
                                       procUid, procEuid, procSuid, procGid, procSupGroups,
                                       adminAudited, wallReady, siblingReads>>
                   ELSE /\ uidMap' = [uidMap EXCEPT ![seat] = reqUid]
                        /\ groupsMap' = [groupsMap EXCEPT ![seat] = reqGroups]
                        /\ homeMode' = [homeMode EXCEPT ![seat] = reqMode]
                        /\ homeOwner' = [homeOwner EXCEPT ![seat] = reqUid]
                        /\ phase' = "ensured"
                        /\ UNCHANGED <<seat, procUid, procEuid, procSuid, procGid, procSupGroups,
                                       adminAudited, wallReady, siblingReads>>

BeginLaunch(asOwner, wallOk) ==
    /\ phase \in {"idle", "ensured"}
    /\ asOwner \in BOOLEAN
    /\ wallOk \in BOOLEAN
    /\ IF IsAdmin(seat)
         THEN IF ~asOwner \/ ~wallOk
                THEN /\ phase' = "refused"
                     /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner,
                                    procUid, procEuid, procSuid, procGid, procSupGroups,
                                    adminAudited, wallReady, siblingReads>>
                ELSE /\ procUid' = "owner_501"
                     /\ procEuid' = "owner_501"
                     /\ procSuid' = "owner_501"
                     /\ procGid' = "owner_501"
                     /\ procSupGroups' = {"nexus_ai_450"}
                     /\ adminAudited' = TRUE
                     /\ wallReady' = TRUE
                     /\ phase' = "running"
                     /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner, siblingReads>>
         ELSE IF asOwner
                THEN IF Fault = "nonadminasowner" /\ wallOk
                       THEN /\ procUid' = "owner_501"
                            /\ procEuid' = "owner_501"
                            /\ procSuid' = "owner_501"
                            /\ procGid' = "owner_501"
                            /\ procSupGroups' = {"nexus_ai_450"}
                            /\ adminAudited' = FALSE
                            /\ wallReady' = TRUE
                            /\ phase' = "running"
                            /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner, siblingReads>>
                       ELSE /\ phase' = "refused"
                            /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner,
                                           procUid, procEuid, procSuid, procGid, procSupGroups,
                                           adminAudited, wallReady, siblingReads>>
                ELSE IF \/ uidMap[seat] = "none"
                        \/ ~wallOk
                        \/ ((uidMap[seat] \notin UnprivAiUids) /\ Fault # "privuid")
                        \/ ((groupsMap[seat] \cap PrivGroups # {}) /\ Fault # "sudoergroup")
                        \/ (homeMode[seat] # "0700" /\ Fault # "sharedhomeread")
                       THEN /\ phase' = "refused"
                            /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner,
                                           procUid, procEuid, procSuid, procGid, procSupGroups,
                                           adminAudited, wallReady, siblingReads>>
                       ELSE /\ procUid' = "root_0"
                            /\ procEuid' = "root_0"
                            /\ procSuid' = "root_0"
                            /\ procGid' = "root_0"
                            /\ procSupGroups' = {"wheel"} \cup groupsMap[seat]
                            /\ adminAudited' = FALSE
                            /\ wallReady' = FALSE
                            /\ phase' = IF Fault = "setuidorder" THEN "dropping_uid" ELSE "dropping_sup"
                            /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner, siblingReads>>

DropSupGroups ==
    /\ phase = "dropping_sup"
    /\ procSupGroups' = groupsMap[seat]
    /\ phase' = "dropping_gid"
    /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner,
                   procUid, procEuid, procSuid, procGid, adminAudited, wallReady, siblingReads>>

DropGid ==
    /\ phase = "dropping_gid"
    /\ procGid' = uidMap[seat]
    /\ phase' = "dropping_uid"
    /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner,
                   procUid, procEuid, procSuid, procSupGroups, adminAudited, wallReady, siblingReads>>

DropUid ==
    /\ phase = "dropping_uid"
    /\ procUid' = uidMap[seat]
    /\ procEuid' = uidMap[seat]
    /\ procSuid' = IF Fault = "regainroot" THEN "root_0" ELSE uidMap[seat]
    /\ phase' = "verifying"
    /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner,
                   procGid, procSupGroups, adminAudited, wallReady, siblingReads>>

VerifyIrreversibleAndWall ==
    /\ phase = "verifying"
    /\ IF (Fault \notin {"regainroot", "setuidorder"}) /\ (procSuid = "root_0" \/ (procSupGroups \cap PrivGroups) # {})
         THEN /\ phase' = "refused"
              /\ wallReady' = FALSE
         ELSE /\ phase' = "running"
              /\ wallReady' = TRUE
    /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner,
                   procUid, procEuid, procSuid, procGid, procSupGroups,
                   adminAudited, siblingReads>>

ProbeReadHome(targetSeat) ==
    /\ phase = "running"
    /\ targetSeat \in Seats
    /\ uidMap[targetSeat] # "none"
    /\ LET canRead == \/ targetSeat = seat
                      \/ procEuid = "root_0"
                      \/ homeMode[targetSeat] = "0755"
                      \/ (IsAdmin(seat) /\ SeatOwner(targetSeat) = SeatOwner(seat))
       IN IF canRead
            THEN siblingReads' = siblingReads \cup {targetSeat}
            ELSE UNCHANGED siblingReads
    /\ UNCHANGED <<seat, phase, uidMap, groupsMap, homeMode, homeOwner,
                   procUid, procEuid, procSuid, procGid, procSupGroups,
                   adminAudited, wallReady>>

Finish ==
    /\ phase \in {"running", "refused"}
    /\ phase' = "idle"
    /\ procUid' = "owner_501"
    /\ procEuid' = "owner_501"
    /\ procSuid' = "owner_501"
    /\ procGid' = "owner_501"
    /\ procSupGroups' = {"nexus_ai_450"}
    /\ adminAudited' = FALSE
    /\ wallReady' = FALSE
    /\ siblingReads' = {}
    /\ UNCHANGED <<seat, uidMap, groupsMap, homeMode, homeOwner>>

Next ==
    \/ \E s \in Seats : SelectSeat(s)
    \/ \E reqU \in {"uid_451", "uid_452", "uid_453", "priv_100", "root_0", "owner_501"} :
       \E reqG \in {{"nexus_ai_450"}, {"nexus_ai_450", "wheel"}} :
       \E reqM \in {"0700", "0755"} :
       \E sym \in BOOLEAN : EnsureUser(reqU, reqG, reqM, sym)
    \/ \E asO, wOk \in BOOLEAN : BeginLaunch(asO, wOk)
    \/ DropSupGroups
    \/ DropGid
    \/ DropUid
    \/ VerifyIrreversibleAndWall
    \/ \E t \in Seats : ProbeReadHome(t)
    \/ Finish

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
TypeOK ==
    /\ seat \in Seats
    /\ phase \in {"idle", "ensured", "dropping_sup", "dropping_gid", "dropping_uid", "verifying", "running", "refused"}
    /\ uidMap \in [Seats -> Uids]
    /\ groupsMap \in [Seats -> SUBSET Groups]
    /\ homeMode \in [Seats -> Modes]
    /\ homeOwner \in [Seats -> Uids]
    /\ procUid \in Uids \ {"none"}
    /\ procEuid \in Uids \ {"none"}
    /\ procSuid \in Uids \ {"none"}
    /\ procGid \in Uids \ {"none"}
    /\ procSupGroups \subseteq Groups
    /\ adminAudited \in BOOLEAN
    /\ wallReady \in BOOLEAN
    /\ siblingReads \subseteq Seats

NonAdminNeverRunsAsOwner ==
    (phase = "running" /\ ~IsAdmin(seat)) =>
        (procUid # "owner_501" /\ procEuid # "owner_501" /\ procUid # "root_0" /\ procEuid # "root_0")

DropOrderAndGroups ==
    (phase = "running" /\ ~IsAdmin(seat)) =>
        (procGid = uidMap[seat] /\ (procSupGroups \cap PrivGroups) = {})

DropIrreversible ==
    (phase = "running" /\ ~IsAdmin(seat)) =>
        (procSuid = procUid /\ procSuid # "root_0")

UnprivilegedUidOnly ==
    \A s \in Seats : (~IsAdmin(s) /\ uidMap[s] # "none") =>
        (uidMap[s] \in UnprivAiUids /\ \A t \in Seats \ {s} : uidMap[t] # uidMap[s])

HomesPrivate0700 ==
    /\ \A s \in Seats : homeMode[s] \in {"none", "0700"}
    /\ (phase = "running" /\ ~IsAdmin(seat)) => (siblingReads \subseteq {seat})

NoSudoerGroup ==
    \A s \in Seats : (~IsAdmin(s) /\ uidMap[s] # "none") => ((groupsMap[s] \cap PrivGroups) = {})

AdminExplicitlyAudited ==
    (phase = "running" /\ IsAdmin(seat)) => adminAudited

CrossOwnerIsolated ==
    (phase = "running" /\ IsAdmin(seat)) => (\A s \in siblingReads : SeatOwner(s) = SeatOwner(seat))
=============================================================================
