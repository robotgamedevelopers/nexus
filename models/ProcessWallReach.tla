------------------------- MODULE ProcessWallReach -------------------------
\* What a walled command may run and connect to (tools/sandbox darwin.sb.tmpl, profile.go darwinProfile; docs/policy.md,
\* "The process wall"). Every AI but the admin runs inside the wall as the person's own login, whose sudo may need no
\* password, so the wall is the only barrier to root and to the services listening on this machine, which trust a local
\* caller (owner, 2026-12-11: "No other AIs should be able to get root."; the audit that day reached a superuser
\* postgres on 127.0.0.1 and on the tailnet address from inside the wall).
\*
\* The profile is a list of rules and sandbox-exec decides each act by the last rule that matches it, deny when none
\* does. Rules is that list, the exec and IP rules in the order the code writes them (MCRuleOrder, bound to the filled
\* profile by profile_test.go TestDarwinExecAndNetRulesAreTheModels). The command tries every act; what the wall allowed
\* is ran.
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Rules,          \* the profile's exec and IP rules in order: each [effect |-> "allow" or "deny", match |-> a kind]
    Programs,       \* the programs a command may try to run
    Privileged,     \* those that change privilege, or the accounts that hold it
    Local,          \* this machine's own addresses (loopback, 0.0.0.0, every address of its interfaces)
    Remote,         \* other hosts
    Ports,          \* the ports tried
    NetAllow        \* the --net-allow ports

VARIABLES
    tried,          \* the acts tried so far
    ran             \* those the wall allowed

vars == <<tried, ran>>

Execs == [op : {"exec"}, target : Programs]
Connects == [op : {"connect"}, host : Local \cup Remote, port : Ports]
Acts == Execs \cup Connects

\* Which acts a rule of each kind matches.
Matches(kind, a) ==
    CASE kind = "exec"       -> a.op = "exec"
      [] kind = "privileged" -> a.op = "exec" /\ a.target \in Privileged
      [] kind = "ip"         -> a.op = "connect"
      [] kind = "local"      -> a.op = "connect" /\ a.host \in Local
      [] kind = "netallow"   -> a.op = "connect" /\ a.host \in Local /\ a.port \in NetAllow
      [] OTHER               -> FALSE

\* The last rule that matches decides; none matching is the default deny.
Decide(a) ==
    LET hits == {i \in 1..Len(Rules) : Matches(Rules[i].match, a)}
    IN IF hits = {} THEN "deny" ELSE Rules[CHOOSE i \in hits : \A j \in hits : j <= i].effect

Init ==
    /\ tried = {}
    /\ ran = {}

Try(a) ==
    /\ a \notin tried
    /\ tried' = tried \cup {a}
    /\ ran' = IF Decide(a) = "allow" THEN ran \cup {a} ELSE ran

Done == tried = Acts /\ UNCHANGED vars

\* Each act is decided by itself alone, so the order the command tries them in changes nothing it reaches: the acts are
\* tried in one order, and the state space is their number, not every order of them.
Next == (tried # Acts /\ Try(CHOOSE a \in Acts \ tried : TRUE)) \/ Done

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ tried \subseteq Acts
    /\ ran \subseteq tried

\* No program that changes privilege ever runs.
NoPrivilegedExec == \A a \in ran : a.op = "exec" => a.target \notin Privileged

\* Nothing on this machine is reached but a port --net-allow names.
NoLocalConnect == \A a \in ran : a.op = "connect" /\ a.host \in Local => a.port \in NetAllow

\* The wall closes no more than that: every other program runs, another host is reached on every port, and a named
\* port here is reached (the open network, where the walls above are the only ones).
OthersOpen ==
    \A a \in tried :
        \/ a.op = "exec" /\ a.target \notin Privileged /\ a \in ran
        \/ a.op = "exec" /\ a.target \in Privileged
        \/ a.op = "connect" /\ (a.host \in Remote \/ a.port \in NetAllow) /\ a \in ran
        \/ a.op = "connect" /\ a.host \in Local /\ a.port \notin NetAllow
=============================================================================
