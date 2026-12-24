------------------------------ MODULE LoginSeed ------------------------------
\* The one-time copy of a shared v1 account's vendor login into one AI's own harness home, and the notice when that
\* copy fails (PlatformWallEnforcer::seed_harness_login_once, UnifiedServerEngine::announce_failed_login_seeds).
\*
\* What is on disk is the whole state: the account's marker (migration/login-seeded/<account>), each AI's login file,
\* the receipt line and the two store keys. The server is one thread, so a copy is one step, except that the server may
\* end inside it: Seed's `stop` says after which write ("end": it did not). The recipient is the roster's to name and
\* may differ from one server to the next, so any AI may be asked for at any step.
EXTENDS Naturals, FiniteSets

CONSTANTS AIs, Admin, Mode   \* Mode "right", or a planted defect: "stuck", "anyclaim", "tellall"

VARIABLES
    marker,    \* [k |-> "none" | "empty" | "claimed" | "ok" | "failed", ai |-> an AI or "-"]
    login,     \* the AIs whose home holds a login
    blocked,   \* the AIs whose home cannot take one (something else stands in its place)
    copied,    \* the AIs the login was ever copied to
    sessions,  \* the AIs (and the admin) with a session the server holds
    logged,    \* receipt lines written
    told,      \* times a notice went out
    heard      \* who was given it

vars == <<marker, login, blocked, copied, sessions, logged, told, heard>>

M(k, ai) == [k |-> k, ai |-> ai]
Stops == {"empty", "claimed", "copied", "end"}

\* Whether this start takes the copy up: a fresh account whose AI has no login, or a copy a server left unfinished
\* before it was anyone's, or while it was this AI's.
Takes(ai) ==
    \/ marker.k = "none" /\ ai \notin login
    \/ Mode # "stuck" /\ marker.k = "empty"
    \/ Mode # "stuck" /\ marker.k = "claimed" /\ (marker.ai = ai \/ Mode = "anyclaim")

Seed(ai, stop) ==
    /\ UNCHANGED <<blocked, sessions, logged, told, heard>>
    /\ IF ~Takes(ai) THEN stop = "end" /\ UNCHANGED <<marker, login, copied>>
       ELSE CASE stop = "empty" ->
                   marker.k = "none" /\ marker' = M("empty", "-") /\ UNCHANGED <<login, copied>>
              [] stop = "claimed" ->
                   marker' = M("claimed", ai) /\ UNCHANGED <<login, copied>>
              [] stop = "copied" ->
                   /\ ai \notin login \cup blocked
                   /\ marker' = M("claimed", ai) /\ login' = login \cup {ai} /\ copied' = copied \cup {ai}
              [] stop = "end" ->
                   IF ai \in login THEN marker' = M("ok", ai) /\ UNCHANGED <<login, copied>>
                   ELSE IF ai \in blocked THEN marker' = M("failed", ai) /\ UNCHANGED <<login, copied>>
                   ELSE marker' = M("ok", ai) /\ login' = login \cup {ai} /\ copied' = copied \cup {ai}

\* A failed copy: one receipt line, whoever is there; then told once, to the AI's own session and the admin's, when
\* either is there.
Hearers == IF Mode = "tellall" THEN sessions ELSE sessions \cap {marker.ai, Admin}
Announce ==
    /\ UNCHANGED <<marker, login, blocked, copied, sessions>>
    /\ IF marker.k = "failed" /\ told = 0
       THEN /\ logged' = 1
            /\ IF Hearers = {} THEN UNCHANGED <<told, heard>>
               ELSE told' = told + 1 /\ heard' = heard \cup Hearers
       ELSE UNCHANGED <<logged, told, heard>>

OpenSession(s) ==
    sessions' = sessions \cup {s} /\ UNCHANGED <<marker, login, blocked, copied, logged, told, heard>>
Block(ai) ==
    ai \notin login /\ blocked' = blocked \cup {ai}
    /\ UNCHANGED <<marker, login, copied, sessions, logged, told, heard>>
SignOut(ai) ==
    ai \in login /\ login' = login \ {ai}
    /\ UNCHANGED <<marker, blocked, copied, sessions, logged, told, heard>>

Init ==
    /\ marker = M("none", "-") /\ login = {} /\ blocked = {} /\ copied = {} /\ sessions = {}
    /\ logged = 0 /\ told = 0 /\ heard = {}
Next ==
    \/ \E ai \in AIs, stop \in Stops : Seed(ai, stop)
    \/ Announce
    \/ \E s \in AIs \cup {Admin} : OpenSession(s)
    \/ \E ai \in AIs : Block(ai) \/ SignOut(ai)
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ marker.k \in {"none", "empty", "claimed", "ok", "failed"}
    /\ marker.ai \in AIs \cup {"-"}
    /\ login \subseteq AIs /\ blocked \subseteq AIs /\ copied \subseteq AIs
    /\ sessions \subseteq AIs \cup {Admin} /\ heard \subseteq AIs \cup {Admin}
    /\ logged \in 0..1

\* A vendor's refresh token works for one holder: the login never reaches two AIs.
OneRecipient == Cardinality(copied) <= 1
\* An unfinished copy is always one some start can finish.
NeverStuck == marker.k \in {"empty", "claimed"} => \E ai \in AIs : Takes(ai)
\* A failure is told at most once, and only to the AI it is about and the admin.
ToldOnce == told <= 1
OnlyItsOwn == heard \subseteq {marker.ai, Admin}
NoticeIsTrue == logged = 1 => marker.k = "failed"
=============================================================================
