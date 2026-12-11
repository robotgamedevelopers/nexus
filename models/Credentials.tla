----------------------------- MODULE Credentials -----------------------------
\* Which credential an AI's GitHub and ssh work runs on, and whether the call may run at all: the broker's decision
\* (policy/rules/server/credentials.star: for_github, for_ssh, for_git, over nexus-config/credentials.json, called by
\* the server through src/server/credentials.h decideCredential), made at every call of nexus_github, nexus_ssh and
\* git-connect.
\*
\* Glenn, 2026-11-30: one central configuration chooses every key and login, a default for all AIs and an optional
\* entry per AI; no driver or harness chooses one, and nothing falls back to his own logins. Before this, each driver
\* chose: gh on the server login (his GitHub account), ssh on his agent, a per-AI ssh alias in one place and a gh
\* config directory in another.
\*
\* The configuration is two levels for each of four things: own[a] and dflt, the GitHub login; ownSSH[a] and dfltSSH,
\* the ssh identity (the code's list of identities, at most one per level here); ownRepos[a] and dfltRepos, the
\* repository grants (the code's owner/name, owner/* and * patterns, abstracted to a level per repository); ownHosts[a]
\* and dfltHosts, the hosts an AI may reach. None and Unset are "not set at this level"; an empty grant is set, to
\* nothing. The person edits any of them at any time (the broker reads the file at each call). Admins may reach every
\* repository and host, on the same resolved credential. last is the broker's latest decision.
\*
\* The rules (invariants): a call runs only on a configured credential, never Personal (the person's own login, which
\* the broker never reads); the AI's own before the default; an ssh identity only for a host it is for; a call runs
\* only with its grant, and is refused for want of a credential only when neither level has one.
\*
\* git-connect and its hosts (2026-12-10: an AI's home leaves GitHub for a second git host). The git hosts are a closed
\* list, GitHosts (github.com, GitHub, and the hosts of git_hosts in the server profile's config.json); a git call
\* names a host, a repository and whether it writes. Its rules: a call runs only toward a host on the list
\* (GitHostClosed), whoever asks, the admin too; only with the repository's grant, the same grant a GitHub call needs
\* (GrantKept); only on an identity that is for that host (GitIdentForHost: an identity for H is used toward H alone);
\* and, toward every host but GitHub, only on the AI's own identity, which no other AI's entry and no default names
\* (GitOwnOnly: used only by the AI that owns it, never the default's, never shared). Toward GitHub the identity is
\* the AI's own, then the default's, as every ssh identity resolves.
\*
\* Faulty names a broker that breaks one rule, for the reversed witnesses: "personal" (a refusal falls back to the
\* person's login), "default-first", "other-ai" (another AI's own login before the default), "no-grant", "any-ident"
\* (an identity whatever its hosts), "git-any-host" (a git call to a host that is not on the list), "git-default" (the
\* default's identity toward a second git host), "git-other-ai" (another AI's identity toward one), "git-any-ident"
\* (the AI's own identity toward a git host it is not for). Bound to the code by tests/server/credentials_walk
\* (CredentialsTrace.tla).
EXTENDS FiniteSets

CONSTANTS AIs, Admins, Logins, Personal, Repos, Hosts, Idents, IdentHosts, RepoGrants, HostGrants, Faulty

\* The closed list of git hosts, and github.com on it.
CONSTANTS GitHosts, GitHub

\* "Not set at this level" for a grant: a model value, since a grant is a function or a set and TLC compares no string
\* with either.
CONSTANT Unset

None == "none"
Levels == {"none", "read", "write"}

ASSUME Admins \subseteq AIs /\ Personal \notin Logins /\ None \notin Logins \cup Idents
ASSUME IdentHosts \in [Idents -> SUBSET Hosts]
ASSUME RepoGrants \subseteq [Repos -> Levels] /\ HostGrants \subseteq SUBSET Hosts
ASSUME GitHosts \subseteq Hosts /\ GitHub \in GitHosts
ASSUME Faulty \in {"none", "personal", "default-first", "other-ai", "no-grant", "any-ident",
                   "git-any-host", "git-default", "git-other-ai", "git-any-ident"}

VARIABLES own, dflt, ownSSH, dfltSSH, ownRepos, dfltRepos, ownHosts, dfltHosts, last

config == <<own, dflt, ownSSH, dfltSSH, ownRepos, dfltRepos, ownHosts, dfltHosts>>
vars == <<config, last>>

Outcomes == {"ran", "refused-grant", "refused-credential"}
Edit == [op : {"edit"}]
Calls == [op : {"github"}, ai : AIs, target : Repos, write : BOOLEAN, outcome : Outcomes, cred : Logins \cup {None, Personal}]
    \cup [op : {"ssh"}, ai : AIs, target : Hosts, write : BOOLEAN, outcome : Outcomes, cred : Idents \cup {None}]
    \cup [op : {"git"}, ai : AIs, host : Hosts, target : Repos, write : BOOLEAN,
           outcome : Outcomes \cup {"refused-host"}, cred : Idents \cup {None}]

TypeOK ==
    /\ own \in [AIs -> Logins \cup {None}] /\ dflt \in Logins \cup {None}
    /\ ownSSH \in [AIs -> Idents \cup {None}] /\ dfltSSH \in Idents \cup {None}
    /\ ownRepos \in [AIs -> RepoGrants \cup {Unset}] /\ dfltRepos \in RepoGrants \cup {Unset}
    /\ ownHosts \in [AIs -> HostGrants \cup {Unset}] /\ dfltHosts \in HostGrants \cup {Unset}
    /\ last \in Edit \cup Calls

----------------------------------------------------------------------------
\* The rules as the configuration states them (what the invariants hold a decision to).

Login(a) == IF own[a] # None THEN own[a] ELSE dflt

For(i, h) == i # None /\ h \in IdentHosts[i]
Ident(a, h) == IF For(ownSSH[a], h) THEN ownSSH[a] ELSE IF For(dfltSSH, h) THEN dfltSSH ELSE None

\* The identity a git call of a's toward h runs on. Toward GitHub, as every ssh identity resolves. Toward any other git
\* host, a's own identity for h and no other: never the default's, and never one another AI's entry or the default
\* names too (Shared), so the identity an AI uses there is its own alone.
Shared(a) == ownSSH[a] = dfltSSH \/ \E b \in AIs \ {a} : ownSSH[b] = ownSSH[a]
GitIdent(a, h) ==
    IF h = GitHub THEN Ident(a, h)
    ELSE IF For(ownSSH[a], h) /\ ~Shared(a) THEN ownSSH[a] ELSE None

RepoGrant(a) == IF ownRepos[a] # Unset THEN ownRepos[a] ELSE dfltRepos
HostGrant(a) == IF ownHosts[a] # Unset THEN ownHosts[a] ELSE dfltHosts

RepoAllows(a, r, w) ==
    \/ a \in Admins
    \/ RepoGrant(a) # Unset /\ (RepoGrant(a)[r] = "write" \/ (~w /\ RepoGrant(a)[r] = "read"))
HostAllows(a, h) == a \in Admins \/ (HostGrant(a) # Unset /\ h \in HostGrant(a))

----------------------------------------------------------------------------
\* The broker as Faulty makes it.

BrokerLogin(a) ==
    CASE Faulty = "default-first" -> IF dflt # None THEN dflt ELSE own[a]
      [] Faulty = "other-ai" /\ own[a] = None /\ \E b \in AIs : own[b] # None ->
            own[CHOOSE b \in AIs : own[b] # None]
      [] Faulty = "personal" /\ Login(a) = None -> Personal
      [] OTHER -> Login(a)

BrokerIdent(a, h) ==
    IF Faulty = "any-ident" /\ ownSSH[a] # None THEN ownSSH[a] ELSE Ident(a, h)

Decide(a, kind, target, w, allows, cred) ==
    LET ok == allows \/ Faulty = "no-grant" IN
    last' = [op |-> kind, ai |-> a, target |-> target, write |-> w,
             outcome |-> IF ~ok THEN "refused-grant" ELSE IF cred = None THEN "refused-credential" ELSE "ran",
             cred |-> IF ok THEN cred ELSE None]

\* nexus_github on repository r (w: a write).
GitHubCall(a, r, w) ==
    /\ Decide(a, "github", r, w, RepoAllows(a, r, w), BrokerLogin(a))
    /\ UNCHANGED config

BrokerGitIdent(a, h) ==
    CASE Faulty = "git-default" /\ h # GitHub /\ GitIdent(a, h) = None /\ For(dfltSSH, h) -> dfltSSH
      [] Faulty = "git-other-ai" /\ h # GitHub /\ GitIdent(a, h) = None /\ \E b \in AIs \ {a} : For(ownSSH[b], h) ->
            ownSSH[CHOOSE b \in AIs \ {a} : For(ownSSH[b], h)]
      [] Faulty = "git-any-ident" /\ ownSSH[a] # None /\ ~Shared(a) -> ownSSH[a]
      [] OTHER -> GitIdent(a, h)

\* git through git-connect toward host h, on repository r (w: a push). The host first: one that is not on the closed
\* list is refused whoever asks; then the repository's grant; then the identity.
GitCall(a, h, r, w) ==
    LET listed == h \in GitHosts \/ Faulty = "git-any-host"
        ok == RepoAllows(a, r, w) \/ Faulty = "no-grant"
        cred == BrokerGitIdent(a, h) IN
    /\ last' = [op |-> "git", ai |-> a, host |-> h, target |-> r, write |-> w,
                outcome |-> IF ~listed THEN "refused-host" ELSE IF ~ok THEN "refused-grant"
                            ELSE IF cred = None THEN "refused-credential" ELSE "ran",
                cred |-> IF listed /\ ok THEN cred ELSE None]
    /\ UNCHANGED config

\* nexus_ssh to host h.
SSHCall(a, h) ==
    /\ Decide(a, "ssh", h, FALSE, HostAllows(a, h), BrokerIdent(a, h))
    /\ UNCHANGED config

\* The person edits credentials.json: any one field, at either level.
EditOwn(a, l) == own' = [own EXCEPT ![a] = l] /\ last' = [op |-> "edit"]
    /\ UNCHANGED <<dflt, ownSSH, dfltSSH, ownRepos, dfltRepos, ownHosts, dfltHosts>>
EditDefault(l) == dflt' = l /\ last' = [op |-> "edit"]
    /\ UNCHANGED <<own, ownSSH, dfltSSH, ownRepos, dfltRepos, ownHosts, dfltHosts>>
EditOwnSSH(a, i) == ownSSH' = [ownSSH EXCEPT ![a] = i] /\ last' = [op |-> "edit"]
    /\ UNCHANGED <<own, dflt, dfltSSH, ownRepos, dfltRepos, ownHosts, dfltHosts>>
EditDefaultSSH(i) == dfltSSH' = i /\ last' = [op |-> "edit"]
    /\ UNCHANGED <<own, dflt, ownSSH, ownRepos, dfltRepos, ownHosts, dfltHosts>>
EditOwnRepos(a, g) == ownRepos' = [ownRepos EXCEPT ![a] = g] /\ last' = [op |-> "edit"]
    /\ UNCHANGED <<own, dflt, ownSSH, dfltSSH, dfltRepos, ownHosts, dfltHosts>>
EditDefaultRepos(g) == dfltRepos' = g /\ last' = [op |-> "edit"]
    /\ UNCHANGED <<own, dflt, ownSSH, dfltSSH, ownRepos, ownHosts, dfltHosts>>
EditOwnHosts(a, g) == ownHosts' = [ownHosts EXCEPT ![a] = g] /\ last' = [op |-> "edit"]
    /\ UNCHANGED <<own, dflt, ownSSH, dfltSSH, ownRepos, dfltRepos, dfltHosts>>
EditDefaultHosts(g) == dfltHosts' = g /\ last' = [op |-> "edit"]
    /\ UNCHANGED <<own, dflt, ownSSH, dfltSSH, ownRepos, dfltRepos, ownHosts>>

\* No credentials.json: nothing set at either level.
Init ==
    /\ own = [a \in AIs |-> None] /\ dflt = None
    /\ ownSSH = [a \in AIs |-> None] /\ dfltSSH = None
    /\ ownRepos = [a \in AIs |-> Unset] /\ dfltRepos = Unset
    /\ ownHosts = [a \in AIs |-> Unset] /\ dfltHosts = Unset
    /\ last = [op |-> "edit"]

Next ==
    \/ \E a \in AIs, r \in Repos, w \in BOOLEAN : GitHubCall(a, r, w)
    \/ \E a \in AIs, h \in Hosts : SSHCall(a, h)
    \/ \E a \in AIs, h \in Hosts, r \in Repos, w \in BOOLEAN : GitCall(a, h, r, w)
    \/ \E a \in AIs, l \in Logins \cup {None} : EditOwn(a, l)
    \/ \E l \in Logins \cup {None} : EditDefault(l)
    \/ \E a \in AIs, i \in Idents \cup {None} : EditOwnSSH(a, i)
    \/ \E i \in Idents \cup {None} : EditDefaultSSH(i)
    \/ \E a \in AIs, g \in RepoGrants \cup {Unset} : EditOwnRepos(a, g)
    \/ \E g \in RepoGrants \cup {Unset} : EditDefaultRepos(g)
    \/ \E a \in AIs, g \in HostGrants \cup {Unset} : EditOwnHosts(a, g)
    \/ \E g \in HostGrants \cup {Unset} : EditDefaultHosts(g)

Spec == Init /\ [][Next]_vars

\* The instances' function-valued constants, which a .cfg cannot write (Credentials.cfg, CredentialsAdmin.cfg and the
\* WCred* witnesses take them with <-): i1 for h1 and i2 for h1 and h2; every grant level of each repository, or write.
\* CfgGitIdentHosts is the git instances': i2 also for h3, a host that is on no git list.
CfgIdentHosts == [i \in {"i1", "i2"} |-> IF i = "i1" THEN {"h1"} ELSE {"h1", "h2"}]
CfgGitIdentHosts == [i \in {"i1", "i2"} |-> IF i = "i1" THEN {"h1"} ELSE {"h1", "h2", "h3"}]
CfgRepoGrants == [Repos -> Levels]
CfgWriteGrants == {[r \in Repos |-> "write"]}

----------------------------------------------------------------------------
\* Invariants. Calls leave the configuration as it was, so last is judged against the configuration it was made on.

IsCall == last.op \in {"github", "ssh", "git"}
RanGit == IsCall /\ last.op = "git" /\ last.outcome = "ran"
Ran == IsCall /\ last.outcome = "ran"

\* Never the person's own login: a call runs on a configured credential or does not run.
NeverPersonal == Ran => last.cred # Personal /\ last.cred # None

\* The AI's own, then the default: a GitHub call runs on exactly Login, an ssh call on exactly Ident.
OwnThenDefault ==
    /\ Ran /\ last.op = "github" => last.cred = Login(last.ai)
    /\ Ran /\ last.op = "ssh" => last.cred = Ident(last.ai, last.target)

\* An ssh identity only for a host it is for.
IdentForHost == Ran /\ last.op = "ssh" => last.target \in IdentHosts[last.cred]

\* A call runs only with its grant.
GrantKept ==
    /\ Ran /\ last.op = "github" => RepoAllows(last.ai, last.target, last.write)
    /\ Ran /\ last.op = "ssh" => HostAllows(last.ai, last.target)
    /\ RanGit => RepoAllows(last.ai, last.target, last.write)

\* A git call runs only toward a host on the closed list.
GitHostClosed == RanGit => last.host \in GitHosts

\* An identity for host H is used toward H alone: a git call runs on an identity that is for its host.
GitIdentForHost == RanGit => last.host \in IdentHosts[last.cred]

\* Toward a git host other than GitHub, only by the AI that owns the identity: its own, which the default and no
\* other AI's entry names. Never the default's, never another AI's, never a shared one.
GitOwnOnly ==
    RanGit /\ last.host # GitHub =>
        /\ last.cred = ownSSH[last.ai]
        /\ last.cred # dfltSSH
        /\ \A b \in AIs \ {last.ai} : ownSSH[b] # last.cred

\* Toward GitHub a git call runs on exactly the identity every ssh call resolves; toward another host on exactly
\* GitIdent.
GitOwnThenDefault == RanGit => last.cred = GitIdent(last.ai, last.host)

\* Refused only for a reason the configuration gives: no grant, or no credential at either level.
RefusedForCause ==
    /\ IsCall /\ last.outcome = "refused-grant" =>
        IF last.op \in {"github", "git"} THEN ~RepoAllows(last.ai, last.target, last.write)
        ELSE ~HostAllows(last.ai, last.target)
    /\ IsCall /\ last.outcome = "refused-credential" =>
        CASE last.op = "github" -> Login(last.ai) = None
          [] last.op = "git" -> GitIdent(last.ai, last.host) = None
          [] OTHER -> Ident(last.ai, last.target) = None
    /\ IsCall /\ last.outcome = "refused-host" => last.op = "git" /\ last.host \notin GitHosts
=============================================================================
