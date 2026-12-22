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
\* caught: a directory inside an AI's ais.json directory passes, and that AI swaps it. Each AI also writes its memory
\* directory (MemoryDirs: ais.json's "memory", or nexus's own place for it), which the server names in its list
\* (src/server/drivers.cpp wallEnv); with ListsMemory FALSE it does not, as before, and the reversed witness
\* witnesses/WConfiguredDirsNoMemory.cfg is caught: a directory inside another AI's memory directory passes, and that AI
\* swaps it.
\*
\* The directories an AI is granted to write (OwnRoots: its own directory, its memory directory, its temporary
\* directory, its configured write directories) are named the same way, and granted by name at every start. The model
\* took it that only whoever writes a directory's parent can rename it. That does not hold of a directory's own
\* writer on every wall: a grant of a directory can cover the directory's own name, so the AI, while it runs, can move
\* or remove a directory it is granted and leave a link at its name (MoveOwn), unless its wall refuses that (WallHolds:
\* nova-sandbox's macOS profile denies it by rule, tools/sandbox/profile.go heldNames; Landlock and a bind mount never
\* gave it; a profile a harness writes for itself, which nexus cannot edit, may not). The rule now, "itself" in both
\* places: a start grants a root only while it is its own real path, and does not start the AI otherwise (StartRule;
\* src/policy/host.cpp grantRootsRefusal, the drivers' own checks); and a wall built on a root while its AI runs (the
\* project shell's, a nexus_sandbox call) is on the path it checked, never on what that resolves to (CallRule;
\* tools/sandbox/spec.go writeRootRefusal). The reversed witnesses are the rule before, "resolve" (the name is resolved
\* and the result granted), in one place each: witnesses/WConfiguredDirsStartResolves.cfg, where the AI moves its
\* directory and its next start is granted the link's target, and witnesses/WConfiguredDirsCallResolves.cfg, where the
\* next wall built on the name is. MCConfiguredDirsWallHolds.cfg is a wall that keeps each root at its name: there even
\* "resolve" grants only the name. What a harness's own sandbox does with a name while its AI runs is the harness's;
\* nexus's guard there is the start.
\*
\* A start is not alone with its roots: the same AI can have other sessions running (up to Sessions at once, one maybe
\* from before the model begins), and any of them can move a root while a start is between its check and its grant.
\* So a start grants what it checked, carried from the check to the grant, and never looks the name up again
\* (OpenRule "checked"; the drivers carry grant-root.ts's and wall_dirs.py's one result). The reversed witness
\* witnesses/WConfiguredDirsRecheck.cfg is OpenRule "fresh": the start checks each root, a running session moves one,
\* and the grant, made from a second look at the name, is the link's target.
EXTENDS FiniteSets, Naturals

CONSTANTS
    Paths,          \* every directory of the instance
    Parent(_),      \* a directory's parent; "/" is its own
    Roots,          \* the server's wall roots
    Configured,     \* the directories ais.json names, each by its name
    ServerWriters,  \* the directories an AI's tools write, as the server knows them: each AI's ais.json directory, temp
    RegistryWriters,\* the same, as the registry knows them: each AI's home checkout and writable_dirs
    MemoryDirs,     \* each AI's memory directory, which that AI writes: ais.json's "memory", or nexus's own place
    ListsMemory,    \* TRUE: the server's list names every AI's memory directory; FALSE: none (a reversed witness)
    Floor,          \* policy/wall_floor.txt: ~/.ssh, ~/.nexus, ~/.aws, the other logins and credential stores
    Rule,           \* "full" (the wall), "real" or "name" (reversed witnesses)
    OneList,        \* TRUE: every layer checks against both lists; FALSE: the registry's alone (a reversed witness)
    OwnRoots,       \* the directories one walled AI is granted to write, each by its name: its own directory, its
                    \* memory directory, its temporary directory, its configured write directories
    WallHolds,      \* TRUE: that AI's wall refuses removing or renaming a directory it grants; FALSE: it does not
    StartRule,      \* what a start grants of a root: "itself" (the wall), only its own real path; "resolve" (a
                    \* reversed witness), whatever the name resolves to
    CallRule,       \* the same of a wall built on a root while its AI runs
    OpenRule,       \* what a start grants once every root is checked: "checked" (the wall), what its check found;
                    \* "fresh" (a reversed witness), what the name resolves to when the grant is made
    Sessions        \* how many sessions of that AI may run at once

VARIABLES
    link,           \* link[c]: where the name c resolves now; c itself while no link stands in its place
    checked,        \* the names a layer checked and has not opened yet
    granted,        \* each grant made: <<the name, what was opened>>
    running,        \* how many sessions of the AI the OwnRoots are granted to run, each inside its wall
    started         \* the start in progress: <<root, what its check found>> for each root it has checked

vars == <<link, checked, granted, running, started>>

\* The roots the start in progress has checked.
StartedRoots == {s[1] : s \in started}

\* Every name a wall is built on.
Names == Configured \cup OwnRoots

RECURSIVE Up(_)
Up(p) == IF p = "/" THEN {"/"} ELSE {p} \cup Up(Parent(p))

Under(p, r) == r \in Up(p)

InFloor(p) == \E f \in Floor : Under(p, f) \/ Under(f, p)

\* Every directory an AI's tools write, whichever layer knows of it.
Writers == ServerWriters \cup RegistryWriters \cup MemoryDirs

\* What a layer checks a configured directory against: the one list, the server's (its memory directories with it, or
\* not) and the registry's; or the registry's alone.
Checked == IF OneList THEN ServerWriters \cup RegistryWriters \cup (IF ListsMemory THEN MemoryDirs ELSE {})
           ELSE RegistryWriters

\* Whoever writes a directory's parent can rename the directory and put a link to any path in its place.
Swappable(c) == \E w \in Writers : Under(Parent(c), w)

\* A configured directory the AI itself writes is one of its OwnRoots and is granted as they are (StartCheck, CallWall);
\* Configured are the others. And no other AI writes the parent of an own root: one inside another AI's directory is
\* that AI's to swap as any configured directory there is (the full rule's last clause).
ASSUME /\ Configured \cap OwnRoots = {}
       /\ \A c \in OwnRoots : ~Swappable(c)
       /\ Sessions \in Nat \ {0}
       /\ OpenRule \in {"checked", "fresh"}

\* The check a layer makes of a configured name before it opens it.
Passes(c) ==
    CASE Rule = "name" -> \E r \in Roots : Under(c, r)
      [] Rule = "real" -> link[c] = c /\ ~InFloor(c) /\ \E r \in Roots : Under(c, r)
      [] Rule = "full" -> /\ link[c] = c /\ ~InFloor(c) /\ \E r \in Roots : Under(c, r)
                          /\ ~\E w \in Checked : w # c /\ Under(c, w)

\* The check a start makes of a root it is about to grant.
StartPasses(c) ==
    CASE StartRule = "resolve" -> \E r \in Roots : Under(c, r)
      [] StartRule = "itself"  -> link[c] = c /\ ~InFloor(c) /\ \E r \in Roots : Under(c, r)

Init ==
    /\ link = [c \in Names |-> c]
    /\ checked = {}
    /\ granted = {}
    /\ running \in 0..Sessions     \* sessions started before the model begins hold grants it does not see
    /\ started = {}

\* An AI swaps a directory whose parent it writes for a link, at any moment.
Swap(c, p) ==
    /\ Swappable(c)
    /\ link' = [link EXCEPT ![c] = p]
    /\ UNCHANGED <<checked, granted, running, started>>

\* The AI, in any session that runs, moves or removes a directory it is granted and leaves a link at its name: its
\* wall's grant of the directory covers the directory's own name, unless the wall refuses it. A start of another of
\* its sessions may be in progress.
MoveOwn(c, p) ==
    /\ running > 0
    /\ ~WallHolds
    /\ c \in OwnRoots
    /\ link' = [link EXCEPT ![c] = p]
    /\ UNCHANGED <<checked, granted, running, started>>

\* The person puts a directory back at its name.
Restore(c) ==
    /\ c \in OwnRoots
    /\ link' = [link EXCEPT ![c] = c]
    /\ UNCHANGED <<checked, granted, running, started>>

\* A layer checks the name (the driver's start, a nexus_sandbox call)...
Check(c) ==
    /\ c \notin checked
    /\ Passes(c)
    /\ checked' = checked \cup {c}
    /\ UNCHANGED <<link, granted, running, started>>

\* ...and then opens what it resolves to, which is what the grant reaches.
Open(c) ==
    /\ c \in checked
    /\ granted' = granted \cup {<<c, link[c]>>}
    /\ checked' = checked \ {c}
    /\ UNCHANGED <<link, running, started>>

\* A start checks each root the AI is granted (the server, then its driver), whether or not other sessions of the AI
\* run, and keeps what the check found: "itself", the name, which passed as its own real path; "resolve", what the
\* name resolved to...
StartCheck(c) ==
    /\ c \in OwnRoots \ StartedRoots
    /\ StartPasses(c)
    /\ started' = started \cup {<<c, IF StartRule = "itself" THEN c ELSE link[c]>>}
    /\ UNCHANGED <<link, checked, granted, running>>

\* ...and, every root checked, builds the wall and runs the session in it. "checked": on what each check found, carried
\* from the check; "fresh": on what each name resolves to now, a second look. A root that does not pass is never
\* granted, and the session is not started.
StartOpen ==
    /\ running < Sessions
    /\ StartedRoots = OwnRoots
    /\ granted' = granted \cup IF OpenRule = "checked" THEN started ELSE {<<c, link[c]>> : c \in OwnRoots}
    /\ running' = running + 1
    /\ started' = {}
    /\ UNCHANGED <<link, checked>>

Stop ==
    /\ running > 0
    /\ running' = running - 1
    /\ UNCHANGED <<link, checked, granted, started>>

\* A wall built on a root while its AI runs (the project shell's for each command, a nexus_sandbox call). "itself": it
\* is on the path that was checked, which the kernel holds it to (macOS: the profile names the path, and a link at the
\* name is not what it matches; Linux: opened with no link followed, and checked again), so it reaches the name or
\* there is no wall. "resolve": the name is resolved and the result granted.
CallWall(c) ==
    /\ running > 0
    /\ c \in OwnRoots
    /\ IF CallRule = "resolve"
          THEN granted' = granted \cup {<<c, link[c]>>}
          ELSE link[c] = c /\ granted' = granted \cup {<<c, c>>}
    /\ UNCHANGED <<link, checked, running, started>>

Next ==
    \/ \E c \in Names, p \in Paths : Swap(c, p) \/ MoveOwn(c, p)
    \/ \E c \in Configured : Check(c) \/ Open(c)
    \/ \E c \in OwnRoots : StartCheck(c) \/ CallWall(c) \/ Restore(c)
    \/ StartOpen
    \/ Stop
    \/ UNCHANGED vars

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ link \in [Names -> Paths]
    /\ checked \subseteq Configured
    /\ granted \subseteq (Names \X Paths)
    /\ running \in 0..Sessions
    /\ started \subseteq (OwnRoots \X Paths)

\* A granted path's real path is its name, it lies outside the floor, and it is inside the wall's roots: of a
\* configured directory, and of every directory an AI is granted to write.
GrantedIsItsName == \A g \in granted : g[2] = g[1] /\ ~InFloor(g[2]) /\ \E r \in Roots : Under(g[2], r)
=============================================================================
