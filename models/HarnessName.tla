----------------------------- MODULE HarnessName -----------------------------
\* A harness's own name for a session, as the Claude driver reads it and nexus-server keeps it (AGENTS.md "Sessions";
\* docs/driver-protocol.md `name`; drivers/claude/src/session-title.ts SessionTitle; Hub::harnessNamed, which sets
\* SessionInfo harnessName, the label's second choice after the person's /name).
\*
\* Claude Code writes the name into the session's transcript file, never into the stream the driver reads: a line of
\* type ai-title when it names the session itself, one of type custom-title for a /rename; the last of each kind holds
\* and a custom title wins over Claude's own. A line is written in pieces: the file can end in the middle of one, which
\* is finished later. The harness moves to a new session (a new file) when its --resume id is lost, or when a new
\* harness starts afresh.
\*
\* The driver keeps its place in the file (`off`: the whole lines read; the code keeps the byte after the last one),
\* reads only whole lines, and on a check reads every whole line added since. It learns a new session from Claude's
\* init (its session line) and then reads that session's file from its start, having forgotten the last one's titles.
\* It writes the name when it differs from the last it wrote in its process, and never an empty one. A new driver
\* process (a restart) has written nothing and reads the file afresh. The server keeps the last name it was given, in
\* the store across restarts (`shown`).
\*
\* Layout: the file is a sequence of title entries (the code's other lines are read and skipped, the walk writes them
\* too); `part` is an entry the harness is still writing at the end of the current file.
EXTENDS Naturals, Sequences

CONSTANTS
    Names,          \* the names a harness gives (none is empty)
    MaxEntries,     \* title lines in one session's file
    MaxSessions,    \* the harness's sessions, one after another
    MaxRestarts     \* driver processes after the first

None == ""
Kinds == {"ai", "custom"}
Entries == [k : Kinds, n : Names]
NoPart == [k |-> "none", n |-> None]

VARIABLES
    sess,       \* the harness's current session, 1..MaxSessions
    log,        \* each session's whole title lines, in its file's order
    part,       \* a title line the harness is still writing at the end of the current session's file, or NoPart
    dsess,      \* the session the driver reads (0: none yet)
    off,        \* the whole title lines of dsess's file the driver has read
    custom,     \* the last custom title it read (None: none)
    ai,         \* the last ai title it read
    said,       \* the last name it wrote in this process (None: none)
    shown,      \* the server's harness name for the session (SessionInfo harnessName)
    wrote,      \* the names the last step wrote, in order
    restarts

vars == <<sess, log, part, dsess, off, custom, ai, said, shown, wrote, restarts>>

\* The last name of kind k among the first m entries of s (None: none).
RECURSIVE LastOf(_, _, _)
LastOf(s, m, k) ==
    IF m = 0 THEN None
    ELSE IF s[m].k = k THEN s[m].n ELSE LastOf(s, m - 1, k)

\* The session's name, from its first m whole lines: its last custom title, else its last ai title.
TitleOf(s, m) == IF LastOf(s, m, "custom") # None THEN LastOf(s, m, "custom") ELSE LastOf(s, m, "ai")

\* The faults the reversed witnesses and the walk's faulty drivers plant (the code's own methods replaced).
Good == [aiWins |-> FALSE, partial |-> FALSE, keep |-> FALSE, repeat |-> FALSE]

TypeOK ==
    /\ sess \in 1..MaxSessions
    /\ log \in [1..MaxSessions -> Seq(Entries)]
    /\ part \in Entries \cup {NoPart}
    /\ dsess \in 0..MaxSessions
    /\ off \in Nat
    /\ custom \in Names \cup {None}
    /\ ai \in Names \cup {None}
    /\ said \in Names \cup {None}
    /\ shown \in Names \cup {None}
    /\ wrote \in Seq(Names \cup {None})
    /\ restarts \in 0..MaxRestarts

Init ==
    /\ sess = 1
    /\ log = [s \in 1..MaxSessions |-> <<>>]
    /\ part = NoPart
    /\ dsess = 0
    /\ off = 0
    /\ custom = None
    /\ ai = None
    /\ said = None
    /\ shown = None
    /\ wrote = <<>>
    /\ restarts = 0

Driver == <<dsess, off, custom, ai, said, shown>>

\* The harness begins a title line of kind k naming n (the file ends in its middle).
BeginWith(k, n) ==
    /\ part = NoPart
    /\ Len(log[sess]) < MaxEntries
    /\ part' = [k |-> k, n |-> n]
    /\ wrote' = <<>>
    /\ UNCHANGED <<sess, log, restarts>> /\ UNCHANGED Driver

\* The harness finishes it.
Finish ==
    /\ part # NoPart
    /\ log' = [log EXCEPT ![sess] = Append(@, [k |-> part.k, n |-> part.n])]
    /\ part' = NoPart
    /\ wrote' = <<>>
    /\ UNCHANGED <<sess, restarts>> /\ UNCHANGED Driver

\* The harness moves to a new session, with a file of its own.
Switch ==
    /\ part = NoPart
    /\ sess < MaxSessions
    /\ sess' = sess + 1
    /\ wrote' = <<>>
    /\ UNCHANGED <<log, part, restarts>> /\ UNCHANGED Driver

\* The driver learns the harness's session (Claude's init: its session line); a new one is read from its start.
LearnWith(mode) ==
    /\ dsess # sess
    /\ dsess' = sess
    /\ IF mode.keep
          THEN UNCHANGED <<off, custom, ai>>
          ELSE /\ off' = 0 /\ custom' = None /\ ai' = None
    /\ wrote' = <<>>
    /\ UNCHANGED <<sess, log, part, said, shown, restarts>>

\* The driver reads every whole line added to its session's file, and writes the name if it changed. The server takes
\* it (Hub::harnessNamed; the pipe is in order, so taking it in the same step loses nothing). A faulty one takes the
\* line still being written as read (partial), lets Claude's own title replace a custom one (aiWins), or writes the
\* name again unchanged (repeat).
CheckWith(mode) ==
    /\ dsess # 0
    /\ LET s == log[dsess]
           whole == Len(s)
           torn == mode.partial /\ dsess = sess /\ part # NoPart /\ off <= whole
           new == IF off < whole THEN [i \in 1..(whole - off) |-> s[off + i]] ELSE <<>>
           c == IF LastOf(new, Len(new), "custom") # None THEN LastOf(new, Len(new), "custom") ELSE custom
           a == IF LastOf(new, Len(new), "ai") # None THEN LastOf(new, Len(new), "ai") ELSE ai
           \* aiWins: an ai title read after a custom one replaces it
           lastAi == mode.aiWins /\ Len(new) > 0 /\ new[Len(new)].k = "ai"
           c2 == IF lastAi THEN None ELSE c
           name == IF c2 # None THEN c2 ELSE a
           say == name # None /\ (name # said \/ mode.repeat)
       IN /\ off' = IF off < whole THEN whole + (IF torn THEN 1 ELSE 0) ELSE off + (IF torn THEN 1 ELSE 0)
          /\ custom' = c2
          /\ ai' = a
          /\ said' = IF say THEN name ELSE said
          /\ shown' = IF say THEN name ELSE shown
          /\ wrote' = IF say THEN <<name>> ELSE <<>>
    /\ UNCHANGED <<sess, log, part, dsess, restarts>>

\* A new driver process: it has read and written nothing; the server keeps what it was given.
Restart ==
    /\ restarts < MaxRestarts
    /\ restarts' = restarts + 1
    /\ dsess' = 0 /\ off' = 0 /\ custom' = None /\ ai' = None /\ said' = None
    /\ wrote' = <<>>
    /\ UNCHANGED <<sess, log, part, shown>>

NextWith(mode) ==
    \/ \E k \in Kinds, n \in Names : BeginWith(k, n)
    \/ Finish
    \/ Switch
    \/ LearnWith(mode)
    \/ CheckWith(mode)
    \/ Restart

Next == NextWith(Good)

Spec == Init /\ [][Next]_vars

\* ---- Properties ----

\* The driver reads only whole lines: its place is never past the last whole line of its session's file.
WholeLines == dsess # 0 => off <= Len(log[dsess])

\* What it holds is what the lines it read say, and nothing of another session's file.
HeldIsRead == dsess # 0 /\ off <= Len(log[dsess]) =>
    /\ custom = LastOf(log[dsess], off, "custom")
    /\ ai = LastOf(log[dsess], off, "ai")

\* The name follows the harness: once the driver has read its session's file to the last whole line, the server holds
\* that session's name, whenever the session has one (a custom title over Claude's own).
Follows == dsess # 0 /\ off = Len(log[dsess]) /\ TitleOf(log[dsess], off) # None /\ said # None =>
    shown = TitleOf(log[dsess], off)

\* What the driver last wrote is what the server holds.
ShownIsSaid == said # None => shown = said

\* A name is written only when it changed, and never empty.
OnlyChanges == [][wrote' # <<>> => /\ Len(wrote') = 1
                                   /\ wrote'[1] # None
                                   /\ wrote'[1] # said]_vars

\* Reversed witnesses: each spec plants one fault (witnesses/WHarnessName*.cfg), which a property must reject.
AiWinsSpec == Init /\ [][NextWith([Good EXCEPT !.aiWins = TRUE])]_vars
PartialSpec == Init /\ [][NextWith([Good EXCEPT !.partial = TRUE])]_vars
KeepSpec == Init /\ [][NextWith([Good EXCEPT !.keep = TRUE])]_vars
RepeatSpec == Init /\ [][NextWith([Good EXCEPT !.repeat = TRUE])]_vars
=============================================================================
