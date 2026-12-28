--------------------------- MODULE EngineWindowKeys ---------------------------
\* Who gets a key (app/engine/key_order.h), asked by the window's host for every press, repeat, release, text,
\* composition and paste.
\*
\* What is open claims the keys, and the first in Order holds them. The lock, help, a secret's card, another card and the
\* Disconnected card come when they will, over anything. A menu opens only while the tab has the keys, or the session's
\* by a key of the tab's; a card that opens closes the drawn ones. A picker (the models, the accounts and the like) is an AI
\* tab's: it opens and goes as a menu does, but the lock, help and a question stand over it and leave it there after. A press is its holder's: its repeats, its release and its text go
\* to that holder or to nobody. One key stands for all: each has an owner of its own. (The code keeps whose the next text is
\* once, for the key pressed last: core sends a press's text before any other key.) Core is asked to give a composition up when
\* the holder changes (core/interface/interface.h Surface text_epoch); here it goes on, as one that was on its way does.
EXTENDS Naturals, Sequences

CONSTANT Bug    \* "none", or the fault a witness plants

Order == <<"lock", "help", "secret", "card", "lost", "picker", "hand_menu", "session_menu", "image_menu", "page", "find_bar", "terminal",
           "prompt", "window">>
Rank(p) == CHOOSE i \in 1..Len(Order) : Order[i] = p
Over == {"lock", "help", "secret", "card", "lost"}
Menus == {"picker", "hand_menu", "session_menu", "image_menu"}
Tabs == {"page", "terminal", "prompt", "window"}
Parts == Over \cup Menus \cup Tabs \cup {"find_bar"}
None == "none"

VARIABLES over,         \* what stands over the window
          menu,         \* the menu that is open, or none
          tab, find,    \* the tab in front, and whether its find bar has the keyboard
          press,        \* whose press the key held down is, or none
          types,        \* whose text comes next from it, or none
          composing,    \* whose composition is under way, or none
          ended,        \* whose just ended, its text still to come, or none
          op, to, of, bind   \* the last step: its name, who was given it ("nobody"), whose it was, and whether the
                             \* window's own bindings might answer it
vars == <<over, menu, tab, find, press, types, composing, ended, op, to, of, bind>>

\* The Disconnected card does not stand over a terminal, whose shell may be this machine's.
Standing(o, t) == IF t = "terminal" THEN o \ {"lost"} ELSE o
Open == Standing(over, tab) \cup (IF menu = None THEN {} ELSE {menu}) \cup (IF find THEN {"find_bar"} ELSE {}) \cup {tab}
First(S) == CHOOSE p \in S : \A q \in S : Rank(p) <= Rank(q)
Holder == First(Open)
Claims(o, m, f, t) == Standing(o, t) \cup (IF m = None THEN {} ELSE {m}) \cup (IF f THEN {"find_bar"} ELSE {}) \cup {t}
TabHas(p) == Rank(p) >= Rank("page")

\* Who a step is for, given whose it is.
Given(owner) == IF owner = Holder THEN Holder ELSE "nobody"

TypeOK ==
    /\ over \subseteq Over /\ menu \in Menus \cup {None} /\ tab \in Tabs /\ find \in BOOLEAN
    /\ press \in Parts \cup {None} /\ types \in Parts \cup {None}
    /\ composing \in Parts \cup {None} /\ ended \in Parts \cup {None}
    /\ to \in Parts \cup {"nobody", None} /\ of \in Parts \cup {None} /\ bind \in BOOLEAN

Init ==
    /\ over = {} /\ menu = None /\ tab = "window" /\ find = FALSE
    /\ press = None /\ types = None /\ composing = None /\ ended = None
    /\ op = "init" /\ to = None /\ of = None /\ bind = FALSE

Keys == <<press, types, composing, ended>>
Quiet(name) == op' = name /\ to' = None /\ of' = None /\ bind' = FALSE /\ UNCHANGED Keys

\* ---- What opens and closes ----
Outlives(m, p) == m = "hand_menu" \/ (m = "picker" /\ p \notin {"secret", "lost"})
OpenOver(p) == /\ p \notin over /\ over' = over \cup {p} /\ menu' = (IF Outlives(menu, p) THEN menu ELSE None) /\ UNCHANGED <<tab, find>> /\ Quiet("open_" \o p)
CloseOver(p) == /\ p \in over /\ over' = over \ {p} /\ UNCHANGED <<menu, tab, find>> /\ Quiet("close_" \o p)
OpenMenu(m) == /\ menu = None /\ TabHas(Holder) /\ (m = "picker" => tab = "prompt") /\ menu' = m /\ UNCHANGED <<over, tab, find>> /\ Quiet("open_" \o m)
CloseMenu == /\ menu # None /\ menu' = None /\ UNCHANGED <<over, tab, find>> /\ Quiet("close_menu")
SetTab(t) == /\ t # tab /\ tab' = t /\ find' = FALSE /\ menu' = None /\ UNCHANGED over /\ Quiet("tab_" \o t)
SetFind(f) == /\ f # find /\ (f => tab = "prompt" /\ over = {} /\ menu = None) /\ find' = f /\ UNCHANGED <<over, menu, tab>>
              /\ Quiet(IF f THEN "find_on" ELSE "find_off")

\* ---- The inputs ----
Given2(owner) == CASE Bug = "release" -> Holder
                   [] OTHER -> Given(owner)
Stays == UNCHANGED <<over, menu, tab, find>>

\* A press: the holder's. `opens`: it opens the session menu, whose press it is from then on.
Down(opens) ==
    /\ press = None
    /\ opens => (TabHas(Holder) /\ menu = None)
    /\ op' = (IF opens THEN "down_opens" ELSE "down") /\ of' = Holder
    /\ to' = (IF Bug = "order" /\ tab = "page" THEN "page" ELSE Holder)
    /\ bind' = TabHas(Holder)
    /\ menu' = (IF opens THEN "session_menu" ELSE menu)
    /\ press' = (IF opens THEN "session_menu" ELSE Holder)
    /\ types' = (IF opens THEN "session_menu" ELSE Holder)
    /\ ended' = None /\ UNCHANGED <<over, tab, find, composing>>

Repeat ==
    /\ press # None
    /\ op' = "repeat" /\ of' = press /\ to' = Given(press)
    /\ bind' = (TabHas(Holder) /\ (press = Holder \/ Rank(press) > Rank("hand_menu")))
    /\ types' = press /\ ended' = None /\ Stays /\ UNCHANGED <<press, composing>>

Up ==
    /\ press # None
    /\ op' = "up" /\ of' = press /\ to' = Given2(press) /\ bind' = FALSE
    /\ press' = None /\ types' = None /\ Stays /\ UNCHANGED <<composing, ended>>

\* The text of a press, of a composition that just ended, or of an input method that says nothing before it.
Text ==
    LET owner == CASE composing # None -> composing
                   [] ended # None -> ended
                   [] types # None -> types
                   [] OTHER -> Holder
    IN /\ op' = "text" /\ of' = owner
       /\ to' = (IF Bug = "text" THEN Holder ELSE Given(owner))
       /\ bind' = FALSE /\ composing' = None /\ ended' = None /\ types' = None /\ Stays /\ UNCHANGED press

Compose ==
    LET owner == IF composing # None THEN composing ELSE IF types # None THEN types ELSE Holder
    IN /\ op' = "compose" /\ of' = owner /\ to' = (IF Bug = "compose" THEN Holder ELSE Given(owner))
       /\ bind' = FALSE /\ composing' = owner /\ types' = None /\ ended' = None /\ Stays /\ UNCHANGED press

EndCompose ==
    /\ composing # None
    /\ op' = "compose_end" /\ of' = composing /\ to' = Given(composing) /\ bind' = FALSE
    /\ ended' = composing /\ composing' = None /\ types' = None /\ Stays /\ UNCHANGED press

Paste ==
    /\ op' = "paste" /\ of' = Holder /\ to' = Holder /\ bind' = FALSE
    /\ types' = None /\ ended' = None /\ Stays /\ UNCHANGED <<press, composing>>

\* The window lost the keyboard.
Blur == /\ op' = "blur" /\ to' = None /\ of' = None /\ bind' = FALSE
        /\ press' = None /\ types' = None /\ composing' = None /\ ended' = None /\ Stays

Next ==
    \/ \E p \in Over : OpenOver(p) \/ CloseOver(p)
    \/ \E m \in Menus : OpenMenu(m)
    \/ CloseMenu
    \/ \E t \in Tabs : SetTab(t)
    \/ \E f \in BOOLEAN : SetFind(f)
    \/ \E o \in BOOLEAN : Down(o)
    \/ Repeat \/ Up \/ Text \/ Compose \/ EndCompose \/ Paste \/ Blur

Spec == Init /\ [][Next]_vars

Inputs == {"down", "down_opens", "repeat", "up", "text", "compose", "compose_end", "paste"}
\* An input changes who holds the keys only where it opens a menu, after it was given.
Then == IF op = "down_opens" THEN First(Claims(over, None, find, tab)) ELSE Holder
\* One holder at a time: what is given is given to it, or to nobody.
OneHolder == op \in Inputs => to \in {Then, "nobody"}
\* A press, its repeats, its release and its text are one part's, and no other's ever.
OneOwner == op \in Inputs => (to = "nobody" \/ to = of)
\* What is typed for a secret, and at the lock, reaches its field and nothing else, and no binding.
SecretIsItsField == (op \in Inputs /\ of \in {"lock", "secret"}) => (to \in {of, "nobody"} /\ ~bind)
\* Under anything open nothing below it is told.
NothingUnder == (op \in Inputs /\ to \in Parts) => \A p \in Claims(over, IF op = "down_opens" THEN None ELSE menu, find, tab) : Rank(to) <= Rank(p)
\* The window's bindings are asked only while the tab has the keys.
BindingsAreTheTabs == bind => TabHas(Then)
=============================================================================
