------------------------ MODULE MCProcessWallReach ------------------------
\* The process wall's exec and IP rules (ProcessWallReach.tla) on the open network with one --net-allow port, as
\* darwinProfile writes them. MCPrivileged is the code's list, entry for entry: tools/sandbox profile.go
\* privilegedPrograms (TestDarwinPrivilegedAreTheModels). MCRuleOrder is the order the filled profile holds them in
\* (TestDarwinExecAndNetRulesAreTheModels). A change to one is a change to both.
EXTENDS ProcessWallReach

MCPrivileged == {
    "/usr/bin/sudo", "/usr/bin/su", "/usr/bin/login", "/usr/bin/newgrp",
    "/usr/libexec/authopen", "/usr/libexec/security_authtrampoline",
    "/usr/bin/dscl", "/usr/sbin/dseditgroup", "/usr/sbin/dsenableroot", "/usr/sbin/sysadminctl", "/usr/sbin/visudo"
}

\* Ordinary programs beside them, which must still run.
MCPrograms == MCPrivileged \cup {"/bin/sh", "/usr/bin/git"}

MCRuleOrder == <<"exec", "ip", "local", "netallow", "privileged">>

MCEffect == [exec |-> "allow", ip |-> "allow", local |-> "deny", netallow |-> "allow", privileged |-> "deny"]

MCRules == [i \in 1..Len(MCRuleOrder) |-> [effect |-> MCEffect[MCRuleOrder[i]], match |-> MCRuleOrder[i]]]

\* Reversed witnesses: the local deny before the IP allow, which then wins (WProcessWallReachLocalFirst), and the
\* privilege deny before the exec allow (WProcessWallReachPrivilegedFirst).
WLocalFirstOrder == <<"exec", "local", "ip", "netallow", "privileged">>
WLocalFirstRules == [i \in 1..Len(WLocalFirstOrder) |-> [effect |-> MCEffect[WLocalFirstOrder[i]], match |-> WLocalFirstOrder[i]]]

WPrivilegedFirstOrder == <<"privileged", "exec", "ip", "local", "netallow">>
WPrivilegedFirstRules == [i \in 1..Len(WPrivilegedFirstOrder) |-> [effect |-> MCEffect[WPrivilegedFirstOrder[i]], match |-> WPrivilegedFirstOrder[i]]]
=============================================================================
