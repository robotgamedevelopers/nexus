--------------------------- MODULE ImportedMemory ---------------------------
\* Where an AI's memory is once an import brought it (app/engine/imported_memory.cpp imported_memory_dir).
\*
\* What is on disk is the whole state: the directory in v2's own state (staged), <home>/working-memory in each home the
\* AI may be given (place), and the place recorded in the mark. The server is one thread; a move is two steps, the record
\* and the rename, and the server may end between them ("recorded"). The roster may name another home, or none, at any
\* open. Outside the server: somebody else's directory may be at a place; the AI writes or removes what it is given.
EXTENDS Naturals

CONSTANTS Homes, Mode   \* Mode "right", or a planted defect: "follow", "exists", "over"

VARIABLES
    staged,    \* "notes" | "empty" | "none"
    place,     \* [Homes -> "none" | "empty" | "other" | "notes"]
    record,    \* a home, or "-"
    home,      \* the home ais.json names now, or "-"
    kept,      \* the notes were not removed by the AI itself
    used       \* where the last open said the memory is: "staged", a home, or "-" (it did not say)

vars == <<staged, place, record, home, kept, used>>

\* The memory still to be moved is in v2's own directory. "exists": a directory there is taken for it, notes or not.
Staged == staged = "notes" \/ (Mode = "exists" /\ staged = "empty")
Free(h) == place[h] \in {"none", "empty"} \/ (Mode = "over" /\ place[h] = "other")
Moved == IF Mode = "follow" /\ home # "-" THEN home ELSE record

Open(stop) ==
    /\ UNCHANGED <<home, kept>>
    /\ IF Staged
       THEN IF home # "-" /\ Free(home)
            THEN /\ record' = home
                 /\ IF stop = "recorded"
                    THEN used' = "-" /\ UNCHANGED <<staged, place>>
                    ELSE /\ used' = home /\ staged' = "none"
                         /\ place' = [place EXCEPT ![home] = staged]
            ELSE stop = "end" /\ used' = "staged" /\ UNCHANGED <<staged, place, record>>
       ELSE /\ stop = "end"
            /\ UNCHANGED record
            /\ IF Moved = "-"
               THEN /\ used' = "staged" /\ UNCHANGED place
                    /\ staged' = IF staged = "none" THEN "empty" ELSE staged
               ELSE /\ used' = Moved /\ UNCHANGED staged
                    /\ place' = [place EXCEPT ![Moved] = IF @ = "none" THEN "empty" ELSE @]

SetHome(h) == home' = h /\ UNCHANGED <<staged, place, record, kept, used>>
\* Something else makes a directory with files of its own where there is none.
Other(h) == place[h] = "none" /\ place' = [place EXCEPT ![h] = "other"]
            /\ UNCHANGED <<staged, record, home, kept, used>>
\* An empty directory appears again in v2's own state.
Remake == staged = "none" /\ staged' = "empty" /\ UNCHANGED <<place, record, home, kept, used>>
\* The AI removes the memory it was given, whole.
Remove ==
    /\ UNCHANGED <<record, home, used>>
    /\ CASE used = "staged" /\ staged = "notes" ->
              staged' = "none" /\ kept' = FALSE /\ UNCHANGED place
         [] used \in Homes /\ place[used] = "notes" ->
              place' = [place EXCEPT ![used] = "none"] /\ kept' = FALSE /\ UNCHANGED staged
         [] OTHER -> FALSE

Init == staged = "notes" /\ place = [h \in Homes |-> "none"] /\ record = "-" /\ home = "-" /\ kept = TRUE /\ used = "-"
Next == \/ \E s \in {"recorded", "end"} : Open(s)
        \/ \E h \in Homes \cup {"-"} : SetHome(h)
        \/ \E h \in Homes : Other(h)
        \/ Remake \/ Remove
Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ staged \in {"notes", "empty", "none"}
    /\ place \in [Homes -> {"none", "empty", "other", "notes"}]
    /\ record \in Homes \cup {"-"} /\ home \in Homes \cup {"-"} /\ kept \in BOOLEAN
    /\ used \in Homes \cup {"-", "staged"}

At(d) == IF d = "staged" THEN staged ELSE place[d]
\* One memory: until the AI removes it, there is exactly one, and an open that says where it is says where the notes are.
One == {d \in Homes \cup {"staged"} : At(d) = "notes"}
MemoryKept == kept => \E d \in One : One = {d}
MemoryFound == kept /\ used # "-" => At(used) = "notes"
\* Nobody else's directory is taken for it, or written over.
NotOthers == used \in Homes => place[used] # "other" \/ ~kept
OthersKept == [][\A h \in Homes : place[h] = "other" => place'[h] = "other"]_vars
=============================================================================
