---------------------------- MODULE ProcessWall ----------------------------
\* The process wall's reads, as an allow-list (docs/policy.md, "The process wall"; owner, 2026-11-30: "again file
\* access only by whitelist, not blacklist"). A command an AI runs walks the file system: from /, from ~, from a
\* directory above its own (find /, find ~, find ../../..). Each directory it reaches is a read the wall decides
\* before the OS is asked. A read the wall allows reaches the OS, and the OS answers for the path the file system
\* resolves it to (the data volume's firmlink: /System/Volumes/Data/Users is /Users); a read the wall denies never
\* reaches the OS, so macOS's privacy check (TCC) is never asked and never puts up a prompt.
\*
\* The incident, 2026-11-30: an AI's `find / -name tla2tools.jar` walked the disk, and the reads that reached the OS
\* put up "access your Apple Music", Photos and network volume prompts. The wall then granted /System and /Library
\* whole (WProcessWallWholeSystem: /System/Volumes/Data holds every home directory) and was a deny-list for the AI
\* with no sandbox; it is now the allow-list AllowRead below, the same list as tools/sandbox darwinRoots, the Claude
\* driver's kSystemReads and policy/rules/server/wall.star SYSTEM_READS (each code list is checked equal to
\* SystemRoots in MCProcessWall.tla by its own unit test).
\*
\* Paths are strings; the tree (Parent) and the firmlinks (Canon) are the instance's (MCProcessWall.tla).
EXTENDS FiniteSets

CONSTANTS
    Paths,          \* every directory of the instance
    Parent(_),      \* a directory's parent; "/" is its own
    Canon(_),       \* where the file system resolves a path (the firmlink folded)
    SystemRoots,    \* the system's read-only roots the wall grants
    AIDir,          \* the AI's own directory
    TmpDir,         \* the temporary directory
    Home,           \* the home directory
    Private,        \* the folders macOS guards with a privacy prompt (Music, Pictures, Documents, network volumes, ...)
    Starts,         \* where a walk may start: /, ~, a directory above the AI's own, a firmlink
    Extra           \* more granted roots: {} in the wall, a widening in a reversed witness

VARIABLES
    frontier,       \* directories the walk has found and not yet read
    reached,        \* what reached the OS: each read the wall allowed, as the file system resolves it
    denied          \* the reads the wall refused

vars == <<frontier, reached, denied>>

\* The directories above p and p itself.
RECURSIVE Up(_)
Up(p) == IF p = "/" THEN {"/"} ELSE {p} \cup Up(Parent(p))

Under(p, r) == r \in Up(p)

Children(d) == {p \in Paths : p # "/" /\ Parent(p) = d}

\* The allow-list: the system roots, the AI's own directory and the temporary one; and "/" itself to list, never below.
AllowRead == SystemRoots \cup {AIDir, TmpDir} \cup Extra

Granted(p) == p = "/" \/ \E r \in AllowRead : Under(p, r)

Init ==
    /\ frontier = Starts
    /\ reached = {}
    /\ denied = {}

\* The walk reads one directory it has found: the wall decides, and an allowed read lists its children.
Read(p) ==
    /\ p \in frontier
    /\ IF Granted(p)
       THEN /\ reached' = reached \cup {Canon(p)}
            /\ frontier' = (frontier \ {p}) \cup {c \in Children(p) : c \notin reached' \cup denied}
            /\ UNCHANGED denied
       ELSE /\ denied' = denied \cup {p}
            /\ frontier' = frontier \ {p}
            /\ UNCHANGED reached

Done == frontier = {} /\ UNCHANGED vars

\* What the walk reaches does not depend on the order it reads in (each read is decided by its path alone), so the
\* walk reads in one order: the state space is the walk's length, not every order of it.
Next == (frontier # {} /\ Read(CHOOSE p \in frontier : TRUE)) \/ Done

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ frontier \subseteq Paths
    /\ reached \subseteq Paths
    /\ denied \subseteq Paths

\* No read of a private folder, or of anything in one, ever reaches the OS: macOS is never asked, so never prompts.
NoPrivateReached == \A q \in reached : \A x \in Private : ~Under(q, x)

\* Every read that reaches the OS is on the allow-list as the file system resolves it, not only as it was spelled.
OnlyAllowList == \A q \in reached : q = "/" \/ \E r \in AllowRead : Under(q, r)

\* The home directory and every directory above the AI's own are never read whole (listed).
NoWalkAbove == \A q \in reached : q # Home /\ (q = "/" \/ ~(q # AIDir /\ Under(AIDir, q)))
=============================================================================
