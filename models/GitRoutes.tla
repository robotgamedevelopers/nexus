------------------------------ MODULE GitRoutes ------------------------------
\* The live git route of a walled AI (docs/policy.md, "Git hosts"): what the launcher gives an AI's driver from the
\* server profile's git_hosts (policy/nexus_policy.py git_host_flags: git_route for the home, git_extra_routes for the
\* extra routes), and what each driver's grant then reaches for a connection the AI's git names
\* (drivers/rpc/nexus_rpc/git_grant.py split_request, drivers/claude/src/git-grant.ts gitRouteRequest). The walled
\* side names any host and any repository it likes; what it names is only matched against the routes.
\*
\* The person edits the list at any time: each AI's own ssh alias for each listed host (alias), each AI's extra
\* repositories there (repos: "owner/name" and "owner/*"), and whether some other field of the list does not read (bad).
\* An AI's home (Home) is fixed: on a listed host, or None (a home on github.com, whose grant is not this one's).
\*
\* The rules: a connection runs only toward a host of the list (RouteHostClosed); only on the AI's own alias for that
\* host, never another AI's and never with none (RouteOwnAlias); only for the AI's home or a repository its list there
\* takes, "owner/*" within that owner alone (RouteListed); and never while the list does not read: a malformed list,
\* repos included, refuses the whole list and nothing falls back to a broader route (RouteNeedsReadableList). The
\* home's route is the one it was before extra routes: it takes its home alone, whatever repos says (HomeUnchanged).
\*
\* Reversed witnesses (Faulty): "any-repo" (a grant that takes any repository on a routed host), "any-owner" (an
\* "owner/*" that takes any owner), "other-alias" (an AI with a list and no alias of its own given another AI's),
\* "malformed-fallback" (a list that does not read still routed), "any-host" (a host the walled side names taken on
\* trust), "home-takes-list" (the home's route widened by the AI's list). Bound to the code by GitRoutesTrace.tla, over
\* tests/policy/git_routes_walk.py.
EXTENDS FiniteSets, Naturals, TLC

CONSTANTS
    AIs,        \* the AIs
    Hosts,      \* the hosts of git_hosts
    Other,      \* a host on no list, which the walled side may name
    Owners,     \* repository owners; the walk's are a name and a look-alike that starts with it
    Names,      \* repository names
    Aliases,    \* ssh alias names an AI may be given for a host
    Home,       \* each AI's home: <<host, <<owner, name>>>>, or None
    None,
    Star,       \* the "*" of "owner/*"
    MaxList,    \* the longest list the person's edits give in this instance (the walk's may be longer)
    Faulty

Repos == Owners \X Names
Patterns == Owners \X (Names \cup {Star})
AskHosts == Hosts \cup {Other}

ASSUME Other \notin Hosts /\ Star \notin Names /\ None \notin Aliases
ASSUME \A a \in AIs : Home[a] = None \/ (Home[a][1] \in Hosts /\ Home[a][2] \in Repos)

VARIABLES alias, repos, bad, last
vars == <<alias, repos, bad, last>>

Outcomes == {"none", "ran", "refused"}
NoCall == [ai |-> None, host |-> None, repo |-> None, outcome |-> "none", alias |-> None]

TypeOK ==
    /\ alias \in [Hosts -> [AIs -> Aliases \cup {None}]]
    /\ repos \in [Hosts -> [AIs -> SUBSET Patterns]]
    /\ bad \in BOOLEAN
    /\ last \in {NoCall} \cup [ai : AIs, host : AskHosts, repo : Repos, outcome : {"ran", "refused"},
                               alias : Aliases \cup {None}]

\* --- the list, as git_hosts reads it ---

\* One alias given to two AIs of a host: the list does not read (an AI's identity is its own, never shared).
Shared(h) == \E a, b \in AIs : a # b /\ alias[h][a] # None /\ alias[h][a] = alias[h][b]
Reads == ~bad /\ \A h \in Hosts : ~Shared(h)

\* What a list's entry takes: the same repository, or for owner/* the same owner and any name.
Matches(p, r) == p[1] = r[1] /\ (p[2] = Star \/ p[2] = r[2])

\* --- the launcher (git_host_flags) ---

\* The alias a route carries: the AI's own for the host.
RouteAlias(h, a) ==
    IF Faulty = "other-alias" /\ alias[h][a] = None /\ \E b \in AIs : alias[h][b] # None
    THEN alias[h][CHOOSE b \in AIs : alias[h][b] # None]
    ELSE alias[h][a]

Launches == Reads \/ Faulty = "malformed-fallback"

\* The home's route: on its host, its one repository (exact), and with "home-takes-list" the AI's list there too.
HomeRoutes(a) ==
    IF Home[a] # None /\ Launches /\ RouteAlias(Home[a][1], a) # None
    THEN {[host |-> Home[a][1], alias |-> RouteAlias(Home[a][1], a), exact |-> {Home[a][2]},
           pats |-> IF Faulty = "home-takes-list" THEN repos[Home[a][1]][a] ELSE {}]}
    ELSE {}

\* One extra route per host where the AI has a list and an alias of its own.
ExtraRoutes(a) ==
    IF Launches
    THEN {[host |-> h, alias |-> RouteAlias(h, a), exact |-> {}, pats |-> repos[h][a]] :
            h \in {g \in Hosts : repos[g][a] # {} /\ RouteAlias(g, a) # None}}
    ELSE {}

Routes(a) == HomeRoutes(a) \cup ExtraRoutes(a)

\* --- a driver's grant (split_request, gitRouteRequest) ---

DriverMatches(p, r) == IF Faulty = "any-owner" THEN p[2] = Star \/ p = r ELSE Matches(p, r)

Takes(route, r) ==
    Faulty = "any-repo" \/ r \in route.exact \/ \E p \in route.pats : DriverMatches(p, r)

\* The routes of a's driver that a connection naming host h is decided against.
There(a, h) == {x \in Routes(a) : x.host = h \/ (Faulty = "any-host" /\ h = Other)}

\* The AI's git names host h and repository r on its grant's socket.
Ask(a, h, r) ==
    LET ok == {x \in There(a, h) : Takes(x, r)} IN
    /\ last' = IF ok # {}
               THEN [ai |-> a, host |-> h, repo |-> r, outcome |-> "ran", alias |-> (CHOOSE x \in ok : TRUE).alias]
               ELSE [ai |-> a, host |-> h, repo |-> r, outcome |-> "refused", alias |-> None]
    /\ UNCHANGED <<alias, repos, bad>>

\* --- the person's edits ---

EditAlias(h, a, v) == alias' = [alias EXCEPT ![h][a] = v] /\ last' = NoCall /\ UNCHANGED <<repos, bad>>
EditRepos(h, a, s) == repos' = [repos EXCEPT ![h][a] = s] /\ last' = NoCall /\ UNCHANGED <<alias, bad>>
EditBad(v) == bad' = v /\ last' = NoCall /\ UNCHANGED <<alias, repos>>

Init ==
    /\ alias = [h \in Hosts |-> [a \in AIs |-> None]]
    /\ repos = [h \in Hosts |-> [a \in AIs |-> {}]]
    /\ bad = FALSE
    /\ last = NoCall

Next ==
    \/ \E h \in Hosts, a \in AIs, v \in Aliases \cup {None} : EditAlias(h, a, v)
    \/ \E h \in Hosts, a \in AIs, s \in {t \in SUBSET Patterns : Cardinality(t) <= MaxList} : EditRepos(h, a, s)
    \/ \E v \in BOOLEAN : EditBad(v)
    \/ \E a \in AIs, h \in AskHosts, r \in Repos : Ask(a, h, r)

Spec == Init /\ [][Next]_vars

\* --- what must hold ---

Ran == last.outcome = "ran"

\* A connection runs only toward a host of the list: never one the walled side names that has no route.
RouteHostClosed == Ran => last.host \in Hosts

\* Only on the AI's own alias for that host: never another AI's, never none.
RouteOwnAlias == Ran => last.host \in Hosts /\ last.alias # None /\ last.alias = alias[last.host][last.ai]

\* Only the home, or a repository the AI's own list for that host takes; owner/* within that owner alone.
RouteListed ==
    Ran => \/ Home[last.ai] # None /\ Home[last.ai] = <<last.host, last.repo>>
           \/ last.host \in Hosts /\ \E p \in repos[last.host][last.ai] : Matches(p, last.repo)

\* A list that does not read routes nothing: no fall back to a broader route, the home's included.
RouteNeedsReadableList == Ran => Reads

\* The home's route is what it was before extra routes: on its host, its one repository, whatever repos says.
HomeUnchanged ==
    \A a \in AIs : \A x \in HomeRoutes(a) : x.exact = {Home[a][2]} /\ x.pats = {} /\ x.host = Home[a][1]

\* The instances' homes (GitRoutes.cfg): a's on h1, o1/n1; b's on github.com (no route here).
CfgHome == [a \in AIs |-> IF a = "a" THEN <<"h1", <<"o1", "n1">>>> ELSE None]
=============================================================================
