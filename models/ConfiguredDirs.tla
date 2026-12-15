--------------------------- MODULE ConfiguredDirs ---------------------------
\* An AI's configured directories (ais.json writable_dirs and readable_dirs, the driver's --write-dir and --read-dir) on
\* the process wall (ProcessWall.tla; docs/policy.md, "The process wall"). The server names each by its name, and every
\* layer under it (the driver's sandbox, nexus-nova, nova-sandbox) opens what the name resolves to when it uses it. An
\* AI that can write a configured directory's parent can rename the directory and put a link in its place, to any path:
\* ~/.ssh, ~/Documents, another AI's directory.
\*
\* The bug (2026-12-12): each layer checked the name, then granted the resolution. The rule now (src/policy/host.cpp
\* configuredDirRefusal, policy/ai_identity.py directory_refusal, tools/nova plainRoot, tools/sandbox outerRoots, the
\* drivers' own checks): a configured directory is granted only while it is its own real path, off the floor, inside
\* the wall's roots, and never strictly inside a directory an AI writes, so no AI can swap it between the check and the
\* open. Rule is "full" in the wall; "name" (the old rule) and "real" (its own real path alone, which a swap between
\* the check and the open defeats) are the reversed witnesses (witnesses/WConfiguredDirsByName.cfg,
\* witnesses/WConfiguredDirsRealOnly.cfg).
\*
\* Who writes what is told by two layers: the server knows each AI's directory as ais.json names it (ServerWriters), the
\* registry each AI's home checkout and writable_dirs (RegistryWriters), and on a real machine these differ (an AI's
\* ais.json directory under the work root, its registry home on another volume). Every layer checks against the one
\* list, their union (NEXUS_AI_WRITERS, built by the server and completed by the launcher); with OneList FALSE the
\* launcher checks the registry's alone, as it did, and the reversed witness witnesses/WConfiguredDirsTwoLists.cfg is
\* caught: a directory inside an AI's ais.json directory passes, and that AI swaps it.
EXTENDS FiniteSets

CONSTANTS
    Paths,          \* every directory of the instance
    Parent(_),      \* a directory's parent; "/" is its own
    Roots,          \* the server's wall roots
    Configured,     \* the directories ais.json names, each by its name
    ServerWriters,  \* the directories an AI's tools write, as the server knows them: each AI's ais.json directory, temp
    RegistryWriters,\* the same, as the registry knows them: each AI's home checkout and writable_dirs
    Floor,          \* policy/wall_floor.txt: ~/.ssh, ~/.nexus, ~/.aws, the other logins and credential stores
    Rule,           \* "full" (the wall), "real" or "name" (reversed witnesses)
    OneList         \* TRUE: every layer checks against both lists; FALSE: the registry's alone (a reversed witness)

VARIABLES
    link,           \* link[c]: where the name c resolves now; c itself while no link stands in its place
    checked,        \* the names a layer checked and has not opened yet
    granted         \* each grant made: <<the name, what was opened>>

vars == <<link, checked, granted>>

RECURSIVE Up(_)
Up(p) == IF p = "/" THEN {"/"} ELSE {p} \cup Up(Parent(p))

Under(p, r) == r \in Up(p)

InFloor(p) == \E f \in Floor : Under(p, f) \/ Under(f, p)

\* Every directory an AI's tools write, whichever layer knows of it.
Writers == ServerWriters \cup RegistryWriters

\* What a layer checks a configured directory against.
Checked == IF OneList THEN Writers ELSE RegistryWriters

\* Whoever writes a directory's parent can rename the directory and put a link to any path in its place.
Swappable(c) == \E w \in Writers : Under(Parent(c), w)

\* The check a layer makes of a configured name before it opens it.
Passes(c) ==
    CASE Rule = "name" -> \E r \in Roots : Under(c, r)
      [] Rule = "real" -> link[c] = c /\ ~InFloor(c) /\ \E r \in Roots : Under(c, r)
      [] Rule = "full" -> /\ link[c] = c /\ ~InFloor(c) /\ \E r \in Roots : Under(c, r)
                          /\ ~\E w \in Checked : w # c /\ Under(c, w)

Init ==
    /\ link = [c \in Configured |-> c]
    /\ checked = {}
    /\ granted = {}

\* An AI swaps a configured directory for a link, at any moment.
Swap(c, p) ==
    /\ Swappable(c)
    /\ link' = [link EXCEPT ![c] = p]
    /\ UNCHANGED <<checked, granted>>

\* A layer checks the name (the driver's start, a nexus_sandbox call)...
Check(c) ==
    /\ c \notin checked
    /\ Passes(c)
    /\ checked' = checked \cup {c}
    /\ UNCHANGED <<link, granted>>

\* ...and then opens what it resolves to, which is what the grant reaches.
Open(c) ==
    /\ c \in checked
    /\ granted' = granted \cup {<<c, link[c]>>}
    /\ checked' = checked \ {c}
    /\ UNCHANGED link

Next ==
    \/ \E c \in Configured, p \in Paths : Swap(c, p)
    \/ \E c \in Configured : Check(c) \/ Open(c)
    \/ UNCHANGED vars

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ link \in [Configured -> Paths]
    /\ checked \subseteq Configured
    /\ granted \subseteq (Configured \X Paths)

\* A granted path's real path is its name, it lies outside the floor, and it is inside the wall's roots.
GrantedIsItsName == \A g \in granted : g[2] = g[1] /\ ~InFloor(g[2]) /\ \E r \in Roots : Under(g[2], r)
=============================================================================
