--------------------------- MODULE CredentialsTrace ---------------------------
(***************************************************************************)
(* Trace validation: TLC checks that a trace of the server's credential    *)
(* decisions (policy/rules/server/credentials.star, for_github, for_ssh    *)
(* and for_git, called through src/server/credentials.h decideCredential on *)
(* the text of credentials.json) is a behaviour of Credentials.tla. The    *)
(* trace is written by tests/server/credentials_walk as                    *)
(* CredentialsTraceData.tla beside this module. Each record names the      *)
(* step and the state after it; TraceMatches requires the spec's to equal  *)
(* the code's, and a step the spec cannot take is a deadlock. The model's  *)
(* invariants are checked on the trace.                                    *)
(*                                                                         *)
(* The seam: the walk holds the configuration and edits it (the person's   *)
(* part), writes it as credentials.json text, and asks the real policy at  *)
(* each call; the outcome and the credential are the policy's. The model's *)
(* repository p is the walk's o/p, and its grant a level of a pattern for  *)
(* o/p alone; the code's lists of identities have at most one per level.   *)
(* The model's host h1 is the code's github.com (GitHub), h2 the second    *)
(* git host of the walk's config.json git_hosts, h3 a host on no git list. *)
(***************************************************************************)
EXTENDS Naturals, Sequences, TLC, CredentialsTraceData

VARIABLES own, dflt, ownSSH, dfltSSH, ownRepos, dfltRepos, ownHosts, dfltHosts, last, i

M == INSTANCE Credentials WITH
    AIs <- {"a", "r"}, Admins <- {"r"}, Logins <- {"l1", "l2"}, Personal <- "personal", Repos <- {"p"},
    Hosts <- {"h1", "h2", "h3"}, GitHosts <- {"h1", "h2"}, GitHub <- "h1", Idents <- {"i1", "i2"},
    IdentHosts <- ("i1" :> {"h1"} @@ "i2" :> {"h1", "h2", "h3"}),
    RepoGrants <- {("p" :> "none"), ("p" :> "read"), ("p" :> "write")},
    HostGrants <- {{}, {"h1"}, {"h1", "h2"}},
    Faulty <- "none"

ASSUME Len(Trace) >= 1

Step(r) ==
    CASE r.op = "github"             -> M!GitHubCall(r.ai, r.target, r.write)
      [] r.op = "ssh"                -> M!SSHCall(r.ai, r.target)
      [] r.op = "git"                -> M!GitCall(r.ai, r.host, r.target, r.write)
      [] r.op = "edit-own"           -> M!EditOwn(r.ai, r.val)
      [] r.op = "edit-default"       -> M!EditDefault(r.val)
      [] r.op = "edit-own-ssh"       -> M!EditOwnSSH(r.ai, r.val)
      [] r.op = "edit-default-ssh"   -> M!EditDefaultSSH(r.val)
      [] r.op = "edit-own-repos"     -> M!EditOwnRepos(r.ai, r.val)
      [] r.op = "edit-default-repos" -> M!EditDefaultRepos(r.val)
      [] r.op = "edit-own-hosts"     -> M!EditOwnHosts(r.ai, r.val)
      [] r.op = "edit-default-hosts" -> M!EditDefaultHosts(r.val)
      [] OTHER                       -> FALSE

\* The code's state after record i - 1 (none before the first), and its decision when the record is a call.
TraceMatches ==
    i > 1 => LET r == Trace[i - 1] IN
             /\ own = r.own /\ dflt = r.dflt /\ ownSSH = r.ownSSH /\ dfltSSH = r.dfltSSH
             /\ ownRepos = r.ownRepos /\ dfltRepos = r.dfltRepos /\ ownHosts = r.ownHosts /\ dfltHosts = r.dfltHosts
             /\ r.op \in {"github", "ssh"} =>
                    last = [op |-> r.op, ai |-> r.ai, target |-> r.target, write |-> r.write,
                            outcome |-> r.outcome, cred |-> r.cred]
             /\ r.op = "git" =>
                    last = [op |-> r.op, ai |-> r.ai, host |-> r.host, target |-> r.target, write |-> r.write,
                            outcome |-> r.outcome, cred |-> r.cred]

traceVars == <<own, dflt, ownSSH, dfltSSH, ownRepos, dfltRepos, ownHosts, dfltHosts, last, i>>

TraceInit == M!Init /\ i = 1

TraceNext == i <= Len(Trace) /\ Step(Trace[i]) /\ i' = i + 1

Done == i = Len(Trace) + 1 /\ UNCHANGED traceVars

TraceSpec == TraceInit /\ [][TraceNext \/ Done]_traceVars

CredentialsSpec == M!Spec
TypeOK == M!TypeOK
NeverPersonal == M!NeverPersonal
OwnThenDefault == M!OwnThenDefault
IdentForHost == M!IdentForHost
GrantKept == M!GrantKept
RefusedForCause == M!RefusedForCause
GitHostClosed == M!GitHostClosed
GitIdentForHost == M!GitIdentForHost
GitOwnOnly == M!GitOwnOnly
GitOwnThenDefault == M!GitOwnThenDefault
=============================================================================
