------------------------- MODULE VendorConversation -------------------------
\* Which conversation of its harness a session goes on in, by v1's rules (v1.0.80 src/server/supervisor.cpp:2183-2212):
\* app/drivers/sessions.cpp start_driver, drop_session_of_other_dir, turn_prompt, create_or_update_session.
\*
\* A harness keeps a conversation by the directory it was held in and resumes it only there. When the session works
\* somewhere else at a start, its id is dropped and the next prompt carries a summary. One session, one account (another
\* account's conversation is dropped by the import: importer_homes.cpp).
CONSTANTS Dirs, Mode   \* Mode "right", or a planted defect: "resume" (never dropped), "silent" (no summary), "unrecorded",
                       \* "keep" (an id the harness does not have), "drops" (nor does the prompt it was given go on)

VARIABLES
    dir,     \* where the session works
    id,      \* it has a harness conversation's id
    held,    \* the directory recorded for it, "-" when not known
    made,    \* where the harness has it, "-" for none
    hist,    \* the session has been prompted: there is something to know
    owed,    \* the next prompt carries a summary
    alive,   \* a driver runs
    knows,   \* the harness's conversation has what was said so far
    lost,    \* a prompt went to a harness that knew nothing of what was said before
    reached, \* the last prompt came to a harness that took it
    refused  \* the harness has said that it does not have the conversation the session still names
vars == <<dir, id, held, made, hist, owed, alive, knows, lost, reached, refused>>

\* A driver starts in d, the conversation recorded as held in h. The harness reports the one it is in at once; told of one
\* it does not have (it was removed, or is elsewhere), it says so and ends.
Begin(d, h) ==
    LET drop == id /\ h # "-" /\ h # d /\ Mode # "resume"
        resumed == id /\ ~drop
        gone == resumed /\ made # d IN
    /\ dir' = d /\ UNCHANGED <<hist, lost, reached>>
    /\ owed' = (owed \/ ((drop \/ (gone /\ Mode # "keep")) /\ hist /\ Mode # "silent"))
    /\ IF gone
       THEN /\ alive' = FALSE /\ knows' = ~hist
            /\ IF Mode = "keep" THEN refused' = TRUE /\ held' = h /\ UNCHANGED <<id, made>>
               ELSE refused' = FALSE /\ id' = FALSE /\ held' = "-" /\ made' = "-"
       ELSE /\ alive' = TRUE /\ id' = TRUE /\ held' = d /\ made' = d /\ refused' = FALSE
            /\ knows' = IF resumed THEN knows ELSE ~hist

Start == ~alive /\ Begin(dir, held)
\* ais.json names another directory. A driver that runs is started again there.
SetDir(d) ==
    /\ d # dir
    /\ LET h == IF id /\ held = "-" /\ Mode # "unrecorded" THEN dir ELSE held IN
       IF alive THEN Begin(d, h)
       ELSE dir' = d /\ held' = h /\ UNCHANGED <<id, made, hist, owed, alive, knows, lost, reached, refused>>
Send ==
    /\ alive /\ lost' = (lost \/ (hist /\ ~knows /\ ~owed))
    /\ knows' = (knows \/ owed \/ ~hist) /\ hist' = TRUE /\ owed' = FALSE
    /\ reached' = TRUE /\ UNCHANGED <<dir, id, held, made, alive, refused>>
\* A prompt with no driver running: one is started on it. When the harness has lost the conversation, that driver ends and
\* the prompt goes into a new one, with the summary.
Ask ==
    LET drop == id /\ held # "-" /\ held # dir /\ Mode # "resume"
        gone == id /\ ~drop /\ made # dir
        told == owed \/ ((drop \/ gone) /\ hist /\ Mode # "silent") IN
    /\ ~alive /\ alive' = TRUE /\ id' = TRUE /\ held' = dir /\ made' = dir /\ refused' = FALSE
    /\ reached' = ~(gone /\ Mode = "drops") /\ hist' = TRUE
    /\ owed' = (told /\ gone /\ Mode = "drops")
    /\ knows' = (reached' /\ (told \/ ~hist \/ (id /\ ~drop /\ ~gone /\ knows)))
    /\ lost' = (lost \/ (reached' /\ ~knows'))
    /\ UNCHANGED dir
\* The driver ends, or the server does.
Stop == alive /\ alive' = FALSE /\ UNCHANGED <<dir, id, held, made, hist, owed, knows, lost, reached, refused>>
\* The harness's files of the conversation are removed.
Lose == ~alive /\ made # "-" /\ made' = "-" /\ knows' = ~hist
        /\ UNCHANGED <<dir, id, held, hist, owed, alive, lost, reached, refused>>
\* The person's /new: a session with nothing said.
Clear == /\ id' = FALSE /\ held' = "-" /\ made' = "-" /\ hist' = FALSE /\ owed' = FALSE /\ alive' = FALSE /\ knows' = TRUE /\ refused' = FALSE
         /\ UNCHANGED <<dir, lost, reached>>

New(d) == /\ dir = d /\ id = FALSE /\ held = "-" /\ made = "-" /\ hist = FALSE /\ owed = FALSE /\ knows = TRUE
\* As an import leaves them: v1's conversation, its directory recorded or not, or one that begins afresh.
Imported(d, h) == dir = d /\ id = TRUE /\ held = h /\ made = d /\ hist = TRUE /\ owed = FALSE /\ knows = TRUE
Afresh(d) == dir = d /\ id = FALSE /\ held = "-" /\ made = "-" /\ hist = TRUE /\ owed = TRUE /\ knows = FALSE
Init == /\ alive = FALSE /\ lost = FALSE /\ refused = FALSE /\ reached = TRUE
        /\ \E d \in Dirs : New(d) \/ Imported(d, d) \/ Imported(d, "-") \/ Afresh(d)
Begins == Start \/ \E d \in Dirs : SetDir(d)
Next == Start \/ (\E d \in Dirs : SetDir(d)) \/ Send \/ Ask \/ Stop \/ Lose \/ Clear
Spec == Init /\ [][Next]_vars

TypeOK == /\ dir \in Dirs /\ held \in Dirs \cup {"-"} /\ made \in Dirs \cup {"-"}
          /\ {id, hist, owed, alive, knows, lost, reached, refused} \subseteq BOOLEAN
\* A running driver is in a conversation its harness has there.
InPlace == alive => id /\ held = dir /\ made = dir
\* No prompt goes to a harness that knows nothing of what was said before and is not told.
NothingLost == ~lost
\* No session goes on naming a conversation its harness has said it does not have: every start would end the same way.
NoDeadEnd == ~refused
\* A prompt reaches a harness that takes it, whatever became of the conversation before.
Answered == reached
\* A conversation that is where it was held is never asked for from somewhere else.
NeverRefused == [][(Begins /\ made \in Dirs /\ id /\ made # dir') => ~(~alive' /\ ~id')]_vars
=============================================================================
