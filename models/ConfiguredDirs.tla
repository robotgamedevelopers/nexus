--------------------------- MODULE ConfiguredDirs ---------------------------
\* An AI's configured directories (ais.json writable_dirs and readable_dirs, the driver's --write-dir and --read-dir)
\* and the AIs' own directories on the process wall (ProcessWall.tla; docs/policy.md, "The process wall"). The server
\* names each by its name, and every layer under it (the driver's sandbox, nexus-nova, nova-sandbox) opens what the name
\* resolves to when it uses it. An AI that can write a directory's parent can rename the directory and put a link in its
\* place, to any path: ~/.ssh, ~/Documents, another AI's directory.
\*
\* The bug (2026-12-12): each layer checked the name, then granted the resolution. The rule now (src/policy/host.cpp
\* configuredDirRefusal, policy/ai_identity.py directory_refusal, tools/nova plainRoot, tools/sandbox outerRoots, the
\* drivers' own checks): a configured directory is granted only while it is its own real path, off the floor, inside
\* the wall's roots, never strictly inside a directory an AI writes, and, written, never another AI's writer nor holding
\* one (else it would make that AI's directory swappable). An AI's own directory is granted only while it is its own
\* real path. Rule is "full" in the wall; "name" (the old rule), "real" (its own real path alone, which a swap between
\* the check and the open defeats) and "inside" (no check that a directory written holds no other's writer) are the
\* reversed witnesses (witnesses/WConfiguredDirsByName.cfg, WConfiguredDirsRealOnly.cfg, WConfiguredDirsHolds.cfg).
\*
\* Who writes what is told by two layers: the server knows each AI's directory as ais.json names it (ServerWriters), the
\* registry each AI's home checkout and writable_dirs (RegistryWriters), and on a real machine these differ (an AI's
\* ais.json directory under the work root, its registry home on another volume). CheckedBy says which list the check
\* that decides uses. "both" is the wall as it runs from the launcher (nexus_policy ai-driver): the server sends its
\* list (NEXUS_AI_WRITERS), the launcher adds the registry's and checks every configured directory, the server's
\* included, against the union, and hands it to the driver. "registry" is the launcher's old check
\* (witnesses/WConfiguredDirsTwoLists.cfg). "server" is honest about the C++ layer: src/policy/host.cpp checks only the
\* server's own list, so a driver started without the launcher (a drivers line that does not run nexus_policy) is held
\* only that far, and witnesses/WConfiguredDirsServerOnly.cfg shows the gap: a directory inside a writer only the
\* registry knows passes there.
\*
\* The drivers file's lines give directories to write too (--write-dir on a harness's line): every AI on a line writes
\* them, and each such AI opens them by name. The AI checked here runs on OwnLine. A directory inside any line's
\* directory is refused, its own line's included, since another AI on that line could rename it. Its own line's
\* directories are its own for "is" alone (a directory it writes may be one of them, which it writes already), and only
\* where no other line or source names the same one; never for "holds", since the other AIs on its line open them by
\* name, and this AI, writing a directory that holds one, could swap it under them. LineRule is "is" in the wall.
\* Reversed witnesses: "drop" (7af8746c6: the own line's directories left out of the writers altogether,
\* witnesses/WConfiguredDirsOwnLineDropped.cfg), "byvalue" ("is" matched by value, without the condition that no other
\* line or source names the directory, witnesses/WConfiguredDirsOwnLineByValue.cfg, caught by WritesNoOthers),
\* "isholds" (e35845520: the exemption for "holds" as well, witnesses/WConfiguredDirsOwnLineHolds.cfg).
\*
\* The AI's own directory and temporary one (OwnDirs) are its own for "is or holds" only where no other AI or source
\* names them (OwnDirRule "unique"): a directory two AIs share is the other's too. OwnDirRule "byvalue" takes them by
\* value (3f571e1cb), and witnesses/WConfiguredDirsOwnDirByValue.cfg is caught: a directory written that holds a shared
\* one is granted, and the other AI's open of it is swapped. OwnDirRule "serveronly" judges its own against what the
\* server knows alone (ff02cedfa's launcher took the server's NEXUS_AI_OWN_DIRS whole), and
\* witnesses/WConfiguredDirsOwnDirRegistry.cfg is caught by WritesNoOthers: one of its own directories another AI's
\* registry row names is held.
EXTENDS FiniteSets

CONSTANTS
    Paths,          \* every directory of the instance
    Parent(_),      \* a directory's parent; "/" is its own
    Roots,          \* the server's wall roots
    Configured,     \* the directories ais.json or the registry names for an AI, each by its name
    WriteDirs,      \* those of them it writes
    Cwds,           \* each AI's own directory, granted by its name
    ServerWriters,  \* the directories other AIs' tools write, as the server knows them: their ais.json directories, temp
    RegistryWriters,\* the same, as the registry knows them: each AI's home checkout and writable_dirs
    Floor,          \* policy/wall_floor.txt: ~/.ssh, ~/.nexus, ~/.aws, the other logins and credential stores
    Rule,           \* "full" (the wall), "real", "name" or "inside" (reversed witnesses)
    CheckedBy,      \* "both" (the wall), "registry" or "server" (reversed witnesses)
    Lines,          \* the drivers file's lines
    LineWrites,     \* each line's --write-dir directories: every AI on the line writes and opens them
    OwnLine,        \* the line the AI checked here runs on
    LineRule,       \* "is" (the wall), "drop", "byvalue" or "isholds" (reversed witnesses)
    OwnDirs,        \* the AI's own directory and temporary one, as the server knows them (another AI may name one too)
    OwnDirRule,     \* "unique" (the wall: its own only where no other AI or source names it), "byvalue" or
                    \* "serveronly" (unique against what the server knows alone, not the registry's rows: witnesses)
    SwapTo          \* where a link put in a directory's place may point

AllLineWrites == UNION {LineWrites[l] : l \in Lines}

Named == Configured \cup Cwds \cup AllLineWrites

VARIABLES
    link,           \* link[n]: where the name n resolves now; n itself while no link stands in its place
    checked,        \* the names a layer checked and has not opened yet
    granted         \* each grant made: <<the name, what was opened>>

vars == <<link, checked, granted>>

RECURSIVE Up(_)
Up(p) == IF p = "/" THEN {"/"} ELSE {p} \cup Up(Parent(p))

Under(p, r) == r \in Up(p)

InFloor(p) == \E f \in Floor : Under(p, f) \/ Under(f, p)

\* Every directory an AI's tools write, whichever layer knows of it, and the directories written that the wall granted.
Writers == ServerWriters \cup OwnDirs \cup RegistryWriters \cup AllLineWrites \cup {g[2] : g \in {x \in granted : x[1] \in WriteDirs}}

\* Its own directories that no other AI or source names: its own for "is or holds".
OwnDirsUnique == OwnDirs \ (ServerWriters \cup RegistryWriters \cup AllLineWrites)

\* The lines' directories as the check knows them: 7af8746c6 dropped every value its own line names.
LineList == IF LineRule = "drop" THEN AllLineWrites \ LineWrites[OwnLine] ELSE AllLineWrites

\* Its own line's directories that no other line or source names: its own.
OwnExempt == LineWrites[OwnLine] \ (ServerWriters \cup RegistryWriters \cup UNION {LineWrites[l] : l \in Lines \ {OwnLine}})

\* Whether, writing n, the writer w is exempt from the "is or holds" check.
\* Its own directory and temporary one exempt for "is or holds" (where no other AI names them); its own line's for "is".
\* "byvalue" drops the condition that no other line or source names the directory: the exemption matched by value.
Exempt(w, n) ==
    \/ CASE OwnDirRule = "unique" -> w \in OwnDirsUnique
         [] OwnDirRule = "serveronly" -> w \in OwnDirs \ (ServerWriters \cup AllLineWrites)
         [] OwnDirRule = "byvalue" -> w \in OwnDirs
    \/ CASE LineRule = "is" -> w = n /\ w \in OwnExempt
         [] LineRule = "isholds" -> w \in OwnExempt
         [] LineRule = "byvalue" -> w = n /\ w \in LineWrites[OwnLine]
         [] LineRule = "drop" -> FALSE

\* What the check that decides compares a configured directory with.
Checked == CASE CheckedBy = "both" -> ServerWriters \cup OwnDirs \cup RegistryWriters
             [] CheckedBy = "registry" -> RegistryWriters
             [] CheckedBy = "server" -> ServerWriters \cup OwnDirs

\* Whoever writes a directory's parent can rename the directory and put a link to any path in its place.
Swappable(n) == \E w \in Writers : Under(Parent(n), w)

\* The check a layer makes of a name before it opens it. An AI's own directory: its own real path.
Passes(n) ==
    IF n \in (Cwds \cup AllLineWrites) \ Configured THEN link[n] = n
    ELSE CASE Rule = "name" -> \E r \in Roots : Under(n, r)
           [] Rule = "real" -> link[n] = n /\ ~InFloor(n) /\ \E r \in Roots : Under(n, r)
           [] Rule \in {"inside", "full"} ->
                  /\ link[n] = n /\ ~InFloor(n) /\ \E r \in Roots : Under(n, r)
                  /\ ~\E w \in Checked \cup LineList : w # n /\ Under(n, w)
                  /\ (Rule = "full" /\ n \in WriteDirs) =>
                        ~\E w \in Checked \cup LineList : Under(w, n) /\ ~Exempt(w, n)

Init ==
    /\ link = [n \in Named |-> n]
    /\ checked = {}
    /\ granted = {}

\* An AI swaps a directory for a link, at any moment.
Swap(n, p) ==
    /\ Swappable(n)
    /\ link' = [link EXCEPT ![n] = p]
    /\ UNCHANGED <<checked, granted>>

\* A layer checks the name (the driver's start, a nexus_sandbox call)...
Check(n) ==
    /\ n \notin checked
    /\ ~\E g \in granted : g[1] = n   \* each name checked and opened once: the behaviours that matter, fewer states
    /\ Passes(n)
    /\ checked' = checked \cup {n}
    /\ UNCHANGED <<link, granted>>

\* ...and then opens what it resolves to, which is what the grant reaches.
Open(n) ==
    /\ n \in checked
    /\ granted' = granted \cup {<<n, link[n]>>}
    /\ checked' = checked \ {n}
    /\ UNCHANGED link

Next ==
    \/ \E n \in Named, p \in SwapTo : Swap(n, p)
    \/ \E n \in Named : Check(n) \/ Open(n)
    \/ UNCHANGED vars

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ link \in [Named -> Paths \cup SwapTo]
    /\ checked \subseteq Named
    /\ granted \subseteq (Named \X Paths)

\* A granted path's real path is its name, it lies outside the floor, and it is inside the wall's roots.
GrantedIsItsName == \A g \in granted : g[2] = g[1] /\ ~InFloor(g[2]) /\ \E r \in Roots : Under(g[2], r)

\* What another AI writes: every other AI's directory, every registry directory, every line's directory (its own line's
\* the other AIs on that line write too), and its own directories another AI or source names as well.
OthersWrite == ServerWriters \cup RegistryWriters \cup AllLineWrites \cup (OwnDirs \ OwnDirsUnique)

\* A directory granted to write is no directory another AI writes, and holds none, but one of its own line's that no
\* other line or source names, which it writes already.
WritesNoOthers ==
    \A g \in granted : g[1] \in WriteDirs =>
        \A w \in OthersWrite : Under(w, g[2]) => (w = g[2] /\ w \in OwnExempt)
=============================================================================
