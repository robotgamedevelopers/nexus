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
EXTENDS FiniteSets

CONSTANTS
    Paths,          \* every directory of the instance
    Parent(_),      \* a directory's parent; "/" is its own
    Roots,          \* the server's wall roots
    Configured,     \* the directories ais.json names, each by its name
    Writers,        \* the directories an AI's tools write: every AI's own directory, its writable_dirs, the temporary ones
    Floor,          \* ~/.ssh, ~/.nexus, ~/.config/nova-bus and the credential stores
    Rule            \* "full" (the wall), "real" or "name" (reversed witnesses)

VARIABLES
    link,           \* link[c]: where the name c resolves now; c itself while no link stands in its place
    checked,        \* the names a layer checked and has not opened yet
    granted         \* each grant made: <<the name, what was opened>>

vars == <<link, checked, granted>>

RECURSIVE Up(_)
Up(p) == IF p = "/" THEN {"/"} ELSE {p} \cup Up(Parent(p))

Under(p, r) == r \in Up(p)

InFloor(p) == \E f \in Floor : Under(p, f) \/ Under(f, p)

\* Whoever writes a directory's parent can rename the directory and put a link to any path in its place.
Swappable(c) == \E w \in Writers : Under(Parent(c), w)

\* The check a layer makes of a configured name before it opens it.
Passes(c) ==
    CASE Rule = "name" -> \E r \in Roots : Under(c, r)
      [] Rule = "real" -> link[c] = c /\ ~InFloor(c) /\ \E r \in Roots : Under(c, r)
      [] Rule = "full" -> /\ link[c] = c /\ ~InFloor(c) /\ \E r \in Roots : Under(c, r)
                          /\ ~\E w \in Writers : w # c /\ Under(c, w)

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

\* A granted path's real path is its name, and it lies outside the floor.
GrantedIsItsName == \A g \in granted : g[2] = g[1] /\ ~InFloor(g[2])
=============================================================================
