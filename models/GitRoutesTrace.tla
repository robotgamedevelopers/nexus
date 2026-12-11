--------------------------- MODULE GitRoutesTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the live git route (the    *)
(* launcher's --git-host values, policy/nexus_policy.py git_host_flags,    *)
(* and each driver's decision on the line the AI's git sends: the rpc      *)
(* driver's split_request and the Claude driver's gitRouteRequest) is a    *)
(* behaviour of GitRoutes.tla. The trace is written by                     *)
(* tests/policy/git_routes_walk.py as GitRoutesTraceData.tla beside this   *)
(* module. Each record names the step; at a connection TraceMatches        *)
(* requires the spec's decision to equal each driver's, so a step either   *)
(* driver decides otherwise is a violation. The model's invariants are     *)
(* checked on the trace.                                                   *)
(*                                                                         *)
(* The seam: the walk holds the list and edits it (the person's part),     *)
(* writes it as config.json text and asks the real launcher and both real  *)
(* grants at each connection. The model's hosts h1 and h2 are the walk's   *)
(* git-one.example and git-two.example, h3 git-three.example on no list;   *)
(* a and b are ann (home git-one.example:own/alpha) and bob (home on       *)
(* github.com); o1 and o2 are own and own-x; n1 and n2 alpha and beta.     *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, GitRoutesTraceData

VARIABLES alias, repos, bad, last, i

M == INSTANCE GitRoutes WITH
    AIs <- {"a", "b"}, Hosts <- {"h1", "h2"}, Other <- "h3", Owners <- {"o1", "o2"}, Names <- {"n1", "n2"},
    Aliases <- {"x1", "x2"}, None <- "none", Star <- "*", MaxList <- 6,
    Home <- ("a" :> <<"h1", <<"o1", "n1">>>> @@ "b" :> "none"),
    Faulty <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "edit-alias" -> M!EditAlias(r.host, r.ai, r.val)
      [] r.op = "edit-repos" -> M!EditRepos(r.host, r.ai, r.val)
      [] r.op = "edit-bad"   -> M!EditBad(r.val)
      [] r.op = "ask"        -> M!Ask(r.ai, r.host, r.repo)
      [] OTHER               -> FALSE

\* After a connection, the spec's decision is each driver's: the outcome, and the alias a run went on.
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             r.op = "ask" =>
                /\ last.outcome = r.rpc.outcome /\ last.alias = r.rpc.alias
                /\ last.outcome = r.claude.outcome /\ last.alias = r.claude.alias

traceVars == <<alias, repos, bad, last, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

GitRoutesSpec == M!Spec
TypeOK == M!TypeOK
RouteHostClosed == M!RouteHostClosed
RouteOwnAlias == M!RouteOwnAlias
RouteListed == M!RouteListed
RouteNeedsReadableList == M!RouteNeedsReadableList
HomeUnchanged == M!HomeUnchanged
=============================================================================
