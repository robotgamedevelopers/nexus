-------------------------- MODULE AccountPicker --------------------------
EXTENDS Integers, Sequences

\* The window's local preview and the SetAccount request that one input can
\* authorize. A request does not change the session's authoritative account.
Accounts == {"a", "b"}
Tabs == {1, 2}
Sessions == {1, 2, 3}
Auto == "!auto"
Rosters == {<<>>, <<"a">>, <<"b">>, <<"a", "b">>, <<"b", "a">>, <<Auto, "a", "b">>, <<Auto, "b", "a">>}
Directions == {-1, 0, 1}
Names(o) == {o[i] : i \in DOMAIN o}
Modes(o, a) == IF Auto \in Names(o) THEN {Auto, a} ELSE {a}
NoRequest == [session |-> 0, account |-> ""]
Closed == [tab |-> 0, session |-> 0, options |-> <<>>, current |-> "", account |-> "", highlight |-> ""]
Snapshot(t, s, o, c, a) == [tab |-> t, session |-> s, options |-> o, current |-> c, account |-> a]
\* opened: what the last open saw of a sign-in the tab runs (signing: its account, "" none) and the arrow it took.
VARIABLES picker, request, event, observed, opened
vars == <<picker, request, event, observed, opened>>
NoOpen == [signing |-> "", direction |-> 0]
Init == picker = Closed /\ request = NoRequest /\ event = "init" /\ observed = Snapshot(0, 0, <<>>, "", "")
        /\ opened = NoOpen

\* The selection is a name even though the rendered list highlights a row.
Index(o, id) == CHOOSE i \in DOMAIN o : o[i] = id
Advance(o, id, d) ==
    IF id \in Names(o) THEN o[1 + ((Index(o, id) - 1 + d) % Len(o))]
    ELSE IF d < 0 THEN o[Len(o)] ELSE o[1]

\* The row an open starts from: the account the tab is signing in to while that runs (g), else the current one
\* (Glenn, 2026-12-01: the card highlighted the old account under "Signing in to <the new one>").
Focus(o, c, g) == IF g \in Names(o) THEN g ELSE c

Open(t, s, o, c, a, d, ready, g) ==
    /\ picker = Closed /\ observed' = Snapshot(t, s, o, c, a)
    /\ picker' = IF ~ready \/ o = <<>> THEN Closed ELSE [tab |-> t, session |-> s, options |-> o,
                  current |-> c, account |-> a, highlight |-> Advance(o, Focus(o, c, g), d)]
    /\ request' = NoRequest /\ event' = "open" /\ opened' = [signing |-> g, direction |-> d]

Step(d) ==
    /\ picker # Closed /\ UNCHANGED <<observed, opened>>
    /\ picker' = [picker EXCEPT !.highlight = Advance(picker.options, picker.highlight, d)]
    /\ request' = NoRequest /\ event' = "step"

Refresh(t, s, o, c, a) ==
    /\ observed' = Snapshot(t, s, o, c, a) /\ UNCHANGED opened
    /\ picker' = IF picker # Closed /\ t = picker.tab /\ s = picker.session /\ c = picker.current /\ a = picker.account /\ picker.highlight \in Names(o)
                 THEN [picker EXCEPT !.options = o] ELSE Closed
    /\ request' = NoRequest /\ event' = "refresh"

\* Escape, an outside click, a modal prompt or loss of the link dismisses the preview.
Cancel == UNCHANGED <<observed, opened>> /\ picker' = Closed /\ request' = NoRequest /\ event' = "cancel"

\* Enter passes the highlighted name. A row click passes that row's name.
\* A click on an obsolete name, choosing the current account or a second Enter does nothing.
Choose(id) ==
    /\ UNCHANGED <<observed, opened>>
    /\ request' = IF id \in Names(picker.options) /\ id # picker.current
                  THEN [session |-> picker.session, account |-> id] ELSE NoRequest
    /\ picker' = Closed /\ event' = "choose"

Next == \/ \E t \in Tabs, s \in Sessions, o \in Rosters, a \in Accounts \cup {""}, d \in Directions, ready \in BOOLEAN,
              g \in Accounts \cup {""} : \E c \in Modes(o, a) : Open(t, s, o, c, a, d, ready, g)
        \/ \E d \in Directions : Step(d)
        \/ \E t \in Tabs, s \in Sessions, o \in Rosters, a \in Accounts \cup {""} : \E c \in Modes(o, a) : Refresh(t, s, o, c, a)
        \/ Cancel
        \/ \E id \in Accounts \cup {Auto, ""} : Choose(id)
Spec == Init /\ [][Next]_vars

ValidPreview == picker = Closed \/ (picker.tab \in Tabs /\ picker.session \in Sessions
                 /\ picker.options \in Rosters /\ picker.current \in Modes(picker.options, picker.account) /\ picker.account \in Accounts \cup {""}
                 /\ picker.highlight \in Names(picker.options))
LiveBinding == picker = Closed \/ Snapshot(picker.tab, picker.session, picker.options, picker.current, picker.account) = observed
OnlyConfirmationSends == request = NoRequest \/ (event = "choose" /\ picker = Closed)
TargetsDisplayedSession == [][request' # NoRequest =>
    (picker # Closed /\ request'.session = observed.session
     /\ request'.account \in Names(observed.options) /\ request'.account # observed.current)]_vars
\* While a sign-in runs in the tab, an open highlights its account (or the row one arrow from it).
FocusOnSignIn == [][event' = "open" /\ picker' # Closed /\ opened'.signing \in Names(picker'.options) =>
    picker'.highlight = Advance(picker'.options, opened'.signing, opened'.direction)]_vars
RefreshKeepsName == [][event' = "refresh" /\ picker' # Closed =>
    (picker'.highlight = picker.highlight /\ picker'.session = picker.session /\ picker'.tab = picker.tab)]_vars

\* Reversed witness: an open highlights the session's account while another one is being signed in (the bug of
\* 2026-12-01).
OldFocus == \E t \in Tabs, s \in Sessions, o \in Rosters, a \in Accounts \cup {""}, d \in Directions, g \in Accounts :
    \E c \in Modes(o, a) :
    /\ picker = Closed /\ o # <<>> /\ observed' = Snapshot(t, s, o, c, a)
    /\ picker' = [tab |-> t, session |-> s, options |-> o, current |-> c, account |-> a, highlight |-> Advance(o, c, d)]
    /\ request' = NoRequest /\ event' = "open" /\ opened' = [signing |-> g, direction |-> d]
BrokenFocus == Init /\ [][Next \/ OldFocus]_vars
\* Reversed witness: an arrow sends the previewed account before the person confirms.
Premature == /\ picker # Closed /\ picker.highlight # picker.current
             /\ event' = "step" /\ UNCHANGED <<picker, observed, opened>>
             /\ request' = [session |-> picker.session, account |-> picker.highlight]
Broken == Init /\ [][Next \/ Premature]_vars
\* Reversed witness: the desktop keeps a preview when a replacement session arrives.
Stale == /\ picker # Closed /\ observed' = [observed EXCEPT !.session = 1 + (@ % 3)]
         /\ UNCHANGED <<picker, opened>> /\ request' = NoRequest /\ event' = "refresh"
BrokenStale == Init /\ [][Next \/ Stale]_vars
=============================================================================
