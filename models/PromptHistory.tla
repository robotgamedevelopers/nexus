---------------------------- MODULE PromptHistory ----------------------------
\* The prompt's history (src/prompt_history.h PromptHistory, fed by src/view.cpp routePromptHistory): in an AI tab's
\* empty prompt, Up ("older") recalls the newest prompt the person sent in the session the tab shows, Up again the one
\* before, Down ("newer") goes back toward the newest and past it to the empty prompt (Glenn, 2026-12-04: "In the prompt
\* window, if the prompt is empty, can you plesae make up/down select through a list (with repeat) of things I have
\* typed", "no wrap", "history is per-AI tab, per-session.").
\*
\* hist[s] is session s's list of submitted prompts and slash commands, newest first, a run of one text once. The prompt is one tab's: its
\* draft, whether the caret is at the draft's end, and the session the tab shows. The browse is browsing, idx (1-based
\* into hist[session]; 0 when not browsing) and recalled (the entry the prompt was given; "" when not browsing).
\* The person's acts: type (an edit to any other text, "" being deleting to empty), move the caret off the end or back
\* to it, send, Escape, and switch the session the tab shows. Multi is the texts of more than one line, whose browse a
\* caret move ends.
\*
\* States: empty (no browse, draft ""), browsing, edited (no browse, draft not ""). Properties:
\*   NeverOverDraft  a key changes the draft only from the empty prompt or the unedited entry it recalled;
\*   InRange         the browse's index names an entry of the session's list;
\*   EditEnds        while browsing the prompt holds the recalled entry unedited, so an edit has ended the browse and
\*                   the edited text is a draft (which NeverOverDraft keeps);
\*   NoWrap          Up never goes from the oldest to a newer entry, and Down never from the empty prompt to an entry.
\* Fault (reversed witnesses, witnesses/WPromptHistory*.cfg): "overwrite" recalls over a draft; "range" steps Up past
\* the oldest; "edit" keeps the browse through an edit; "wrap" goes from the oldest to the newest.
EXTENDS Naturals, Sequences

CONSTANTS Texts, Multi, Sessions, MaxHist, Fault

VARIABLES draft, caretEnd, session, hist, browsing, idx, recalled, last
vars == <<draft, caretEnd, session, hist, browsing, idx, recalled, last>>

Ops == {"init", "older", "newer", "type", "move", "end", "send", "escape", "switch"}

TypeOK == /\ draft \in Texts \cup {""}
          /\ caretEnd \in BOOLEAN
          /\ session \in Sessions
          /\ \A s \in Sessions : hist[s] \in Seq(Texts) /\ Len(hist[s]) <= MaxHist
          /\ browsing \in BOOLEAN
          /\ idx \in 0..MaxHist + 1
          /\ recalled \in Texts \cup {""}
          /\ last \in Ops

H == hist[session]

Init == /\ draft = ""
        /\ caretEnd = TRUE
        /\ session \in Sessions
        /\ hist = [s \in Sessions |-> <<>>]
        /\ browsing = FALSE
        /\ idx = 0
        /\ recalled = ""
        /\ last = "init"

Stop == browsing' = FALSE /\ idx' = 0 /\ recalled' = ""
Give(i) == browsing' = TRUE /\ idx' = i /\ recalled' = H[i] /\ draft' = H[i] /\ caretEnd' = TRUE

\* Up: from the empty prompt the newest; while browsing the one before, nothing at the oldest.
Older == /\ last' = "older"
         /\ UNCHANGED <<session, hist>>
         /\ IF ~browsing
              THEN IF (draft = "" \/ Fault = "overwrite") /\ Len(H) > 0 THEN Give(1)
                   ELSE UNCHANGED <<draft, caretEnd, browsing, idx, recalled>>
              ELSE IF idx < Len(H) THEN Give(idx + 1)
                   ELSE IF Fault = "range" /\ idx <= MaxHist THEN idx' = idx + 1 /\ UNCHANGED <<draft, caretEnd, browsing, recalled>>
                   ELSE IF Fault = "wrap" /\ idx > 1 THEN Give(1)
                   ELSE UNCHANGED <<draft, caretEnd, browsing, idx, recalled>>

\* Down: while browsing the one after, and past the newest the empty prompt; nothing when not browsing.
Newer == /\ last' = "newer"
         /\ UNCHANGED <<session, hist>>
         /\ IF ~browsing THEN UNCHANGED <<draft, caretEnd, browsing, idx, recalled>>
            ELSE IF idx = 1 THEN Stop /\ draft' = "" /\ caretEnd' = TRUE
            ELSE Give(idx - 1)

Type(t) == /\ t # draft
           /\ last' = "type"
           /\ draft' = t
           /\ caretEnd' = TRUE
           /\ IF Fault = "edit" THEN UNCHANGED <<browsing, idx, recalled>> ELSE Stop
           /\ UNCHANGED <<session, hist>>

\* The caret off the end ends a multi-line entry's browse; back to the end changes nothing else.
Move == /\ last' = "move"
        /\ caretEnd' = FALSE
        /\ IF browsing /\ recalled \in Multi THEN Stop ELSE UNCHANGED <<browsing, idx, recalled>>
        /\ UNCHANGED <<draft, session, hist>>
ToEnd == /\ last' = "end"
         /\ caretEnd' = TRUE
         /\ UNCHANGED <<draft, session, hist, browsing, idx, recalled>>

\* Submit a draft (a message or a slash command the window or server handles): it joins this session's list.
Send == /\ draft # ""
        /\ Len(H) < MaxHist \/ (Len(H) > 0 /\ H[1] = draft)
        /\ last' = "send"
        /\ hist' = [hist EXCEPT ![session] = IF Len(H) > 0 /\ H[1] = draft THEN H ELSE <<draft>> \o H]
        /\ draft' = ""
        /\ caretEnd' = TRUE
        /\ Stop
        /\ UNCHANGED session

Escape == /\ last' = "escape"
          /\ Stop
          /\ UNCHANGED <<draft, caretEnd, session, hist>>

Switch(s) == /\ s # session
             /\ last' = "switch"
             /\ session' = s
             /\ Stop
             /\ UNCHANGED <<draft, caretEnd, hist>>

Next == \/ Older \/ Newer \/ Move \/ ToEnd \/ Send \/ Escape
        \/ \E t \in Texts \cup {""} : Type(t)
        \/ \E s \in Sessions : Switch(s)

Spec == Init /\ [][Next]_vars

NeverOverDraft == [][(last' \in {"older", "newer"} /\ draft' # draft) =>
                       (draft = "" \/ (browsing /\ draft = recalled))]_vars
InRange == browsing => idx \in 1..Len(H)
EditEnds == browsing => draft = recalled /\ (idx \in DOMAIN H => recalled = H[idx])
NoWrap == [][/\ (last' = "older" /\ browsing) => idx' >= idx
             /\ (last' = "newer" /\ ~browsing) => draft' = draft]_vars
=============================================================================
