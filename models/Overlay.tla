------------------------------ MODULE Overlay ------------------------------
(***************************************************************************)
(* When the overlay shows and hides: nexus::OverlayRules (src/overlay.h),  *)
(* with the window that carries out its answers and the OS around it.      *)
(*                                                                         *)
(*   visible  the window is shown (prAppWindowIsVisible)                   *)
(*   active   it has the keyboard (prAppWindowIsActive)                    *)
(*   keyed    the rules' note that it has had the keyboard since it was    *)
(*            last shown (OverlayRules::keyed)                             *)
(*   armed    the key check after a show is pending (a Prax timer)         *)
(*   last     history: the input just handled and the act answered         *)
(*   held     nexus holds the window (main.cpp a.window): carryOut acts    *)
(*            only on a window it holds                                    *)
(*   prior    the app the person was in before the overlay showed has the  *)
(*            keyboard (platform.h rememberOverlayFocusOwner)              *)
(*                                                                         *)
(* Inputs: the hotkey, Escape, a frame (observe: a change of visible or    *)
(* active asks for one), the key check firing, the OS's app switcher       *)
(* (Switch: Command-Tab; Alt-Tab, Win-Tab; Alt-Tab, Super-Tab; the same    *)
(* action on every platform, platform.h watchAppSwitcher). The OS: a show  *)
(* gets the keyboard or not; the overlay loses it (a click on another     *)
(* app); a click on the overlay gives it back. Prax: the window's open,    *)
(* which comes only with a frame of a shown window.                        *)
(*                                                                         *)
(* The keyboard is one: the overlay and the app from before never both     *)
(* have it. A hide of an overlay that has the keyboard gives it back to    *)
(* that app (main.cpp carryOut, platform.h returnOverlayFocus): the        *)
(* panel's orderOut alone left Safari frontmost without a key window       *)
(* (owner, 2026-11-29; witnesses/WOverlayHideStrands).                     *)
(***************************************************************************)
EXTENDS TLC

VARIABLES visible, active, keyed, armed, last, held, prior

vars == <<visible, active, keyed, armed, last, held, prior>>

Acts == {"None", "Show", "Hide"}
Ops == {"init", "hotkey", "escape", "observe", "keycheck", "switch", "lose", "click", "restore", "open"}

\* Each input and each act of the OS leaves nexus's hold on the window as it is: only Open changes it.
Did(op, a) == last' = [op |-> op, act |-> a] /\ held' = held

TypeOK ==
    /\ visible \in BOOLEAN
    /\ active \in BOOLEAN
    /\ keyed \in BOOLEAN
    /\ armed \in BOOLEAN
    /\ last \in [op : Ops, act : Acts]
    /\ held \in BOOLEAN
    /\ prior \in BOOLEAN

\* `h`: whether nexus holds the window before the first input. main.cpp start creates the overlay window itself
\* (prStudioWindowCreate returns it at once), so it does: Init.
InitWith(h) ==
    /\ visible = FALSE
    /\ active = FALSE
    /\ keyed = FALSE
    /\ armed = FALSE
    /\ last = [op |-> "init", act |-> "None"]
    /\ held = h
    /\ prior = TRUE

Init == InitWith(TRUE)

\* The window carrying out an act (main.cpp carryOut). Show covers the screen, shows the window and focuses it, which
\* the OS may or may not answer with the keyboard (`granted`); Hide hides the window, which then has no keyboard. A
\* window nexus does not hold is left as it is. A show that gets the keyboard takes it from the app from before; a hide
\* of the overlay that has it gives it back when `giveBack` (overlay.h overlayReturnsFocus), and one that has lost it
\* leaves it where it went.
CarryWith(a, granted, giveBack) ==
    CASE ~held      -> UNCHANGED <<visible, active, prior>>
      [] a = "Show" -> visible' = TRUE /\ active' = granted /\ prior' = (prior /\ ~granted)
      [] a = "Hide" -> visible' = FALSE /\ active' = FALSE /\ prior' = (prior \/ (active /\ giveBack))
      [] OTHER      -> UNCHANGED <<visible, active, prior>>

Carry(a, granted) == CarryWith(a, granted, TRUE)

\* The key check's timer: Show arms it (prAppTimerSet replaces a pending one), Hide cancels it. carryOut sets no timer
\* for a window it does not hold.
Arm(a) ==
    armed' = CASE ~held      -> armed
               [] a = "Show" -> TRUE
               [] a = "Hide" -> FALSE
               [] OTHER      -> armed

\* The rules (src/overlay.cpp). Each act but None starts the keyboard history again.
Hotkey ==
    LET a == IF visible /\ active THEN "Hide" ELSE "Show" IN
    /\ \E granted \in BOOLEAN : Carry(a, granted)
    /\ Arm(a)
    /\ keyed' = FALSE
    /\ Did("hotkey", a)

Escape ==
    LET a == IF visible THEN "Hide" ELSE "None" IN
    /\ Carry(a, FALSE)
    /\ Arm(a)
    /\ keyed' = IF a = "None" THEN keyed ELSE FALSE
    /\ Did("escape", a)

Observe ==
    LET a == IF visible /\ ~active /\ keyed THEN "Hide" ELSE "None" IN
    /\ Carry(a, FALSE)
    /\ Arm(a)
    /\ keyed' = (visible /\ active)
    /\ Did("observe", a)

\* The check fires once per show.
KeyCheck ==
    LET a == IF visible /\ ~active THEN "Hide" ELSE "None" IN
    /\ armed
    /\ Carry(a, FALSE)
    /\ armed' = FALSE
    /\ keyed' = IF visible THEN active ELSE keyed
    /\ Did("keycheck", a)

\* The OS's app switcher (OverlayRules::switchedAway, main.cpp beginFrame): a shown overlay hides at once, with the
\* keyboard or without, as the hotkey's hide; carried out as a hand-off, so nexus gives no keyboard back: the switcher
\* gives it to the app the person picks, which the OS does after (Lose, or nothing when the overlay had none).
Switch ==
    LET a == IF visible THEN "Hide" ELSE "None" IN
    /\ CarryWith(a, FALSE, FALSE)
    /\ Arm(a)
    /\ keyed' = IF a = "None" THEN keyed ELSE FALSE
    /\ Did("switch", a)

\* The OS. The rules see these at the next frame (Observe).
\* Lose: the keyboard goes to another app, which may be the one from before.
Lose ==
    /\ active
    /\ active' = FALSE
    /\ prior' \in BOOLEAN
    /\ UNCHANGED <<visible, keyed, armed>>
    /\ Did("lose", "None")

Click ==
    /\ visible /\ ~active
    /\ active' = TRUE
    /\ prior' = FALSE
    /\ UNCHANGED <<visible, keyed, armed>>
    /\ Did("click", "None")

\* Native protection can restore an unsolicited loss before Observe. Configuration opt-out and deliberate
\* switching do not take this action. No hidden/unkeyed window is activated; the OS can refuse recovery.
Restore ==
    /\ visible /\ ~active /\ keyed
    /\ active' \in BOOLEAN
    /\ prior' = (prior /\ ~active')
    /\ UNCHANGED <<visible, keyed, armed>>
    /\ Did("restore", "None")

\* Prax. A Studio window's open (main.cpp open, which sets a.window) comes with the window's first frame, and a hidden
\* window has no frames (Prax 2908525: studio_window.h prStudioWindowCreate, app_window.h prAppWindowSetVisible). So
\* a window nexus waits on open for is held only once something else has shown it.
Open ==
    /\ ~held /\ visible
    /\ held' = TRUE
    /\ UNCHANGED <<visible, active, keyed, armed, prior>>
    /\ last' = [op |-> "open", act |-> "None"]

\* A witness passes its broken action in place of the real one.
NextWithSwitch(H, E, O, K, S) == H \/ E \/ O \/ K \/ S \/ Lose \/ Click \/ Restore \/ Open

NextWith(H, E, O, K) == NextWithSwitch(H, E, O, K, Switch)

Next == NextWith(Hotkey, Escape, Observe, KeyCheck)

\* Frames and the key check are taken up: each that a change of state asks for comes.
Spec == Init /\ [][Next]_vars /\ WF_vars(Observe) /\ WF_vars(KeyCheck)

\* Without the fairness: what a finite code trace is checked against.
SafeSpec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
\* Properties

\* Only a shown overlay has had the keyboard.
KeyedOnlyVisible == keyed => visible

\* A hidden overlay never has the keyboard: no focus recovery follows a hide.
NoKeyWhileHidden == active => visible

\* One keyboard: the overlay and the app from before never both have it.
OneKeyboard == ~(active /\ prior)

\* A shown overlay that has not had the keyboard always has a key check coming.
UnkeyedIsChecked == visible /\ ~keyed => armed

\* The hotkey shows the overlay (covers, shows, focuses) from every state but up with the keyboard: after Command-Tab
\* the next press shows it, not merely re-activates it.
HotkeyShows == [][last'.op = "hotkey" /\ ~(visible /\ active) => visible' /\ last'.act = "Show"]_vars

\* The hotkey hides an overlay that is up with the keyboard.
HotkeyHides == [][last'.op = "hotkey" /\ visible /\ active => ~visible']_vars

\* Escape hides the overlay.
EscapeHides == [][last'.op = "escape" => ~visible']_vars

\* A frame or the key check never hides an overlay that has the keyboard: what does not take the keyboard from it (an
\* input method's window, the emoji picker) cannot hide it.
NoHideWhileActive == [][last'.op \in {"observe", "keycheck"} /\ active => visible' = visible]_vars

\* A frame never hides an overlay that has not had the keyboard since it was shown: one just shown is not hidden
\* before the keyboard arrives.
NoHideBeforeKey == [][last'.op = "observe" /\ ~keyed => visible' = visible]_vars

\* Once it has had the keyboard, the frame that sees it lost hides the overlay (Command-Tab, a click on another app).
LossHides == [][last'.op = "observe" /\ visible /\ keyed /\ ~active => ~visible']_vars

\* The key check hides an overlay shown without the keyboard.
RefusedShowHides == [][last'.op = "keycheck" /\ visible /\ ~active => ~visible']_vars

\* A hide of the overlay that has the keyboard gives it back to the app the person was in before it showed, with no
\* click: Escape, Command-Q and the hotkey. Not the app switcher's, which gives it to the app the person picks.
HideReturnsKeyboard == [][last'.act = "Hide" /\ last'.op # "switch" /\ held /\ active => prior']_vars

\* After the OS's app switcher the overlay is hidden (Glenn, 2026-12-02: "When ctrl-tab is pressed (handled by OS),
\* please hide nexus overlay").
SwitchedIsHidden == last.op = "switch" => ~visible

\* The switcher's hide gives no keyboard back: where it goes is the switcher's.
SwitchKeepsKeyboard == [][last'.op = "switch" => prior' = prior]_vars

\* A hide of an overlay that has lost the keyboard (Command-Tab, a click on another app) leaves it where it went.
HideKeepsOthers == [][last'.act = "Hide" /\ ~active => prior' = prior]_vars

\* The overlay never stands over other apps without the keyboard for good.
NeverStranded == (visible /\ ~active) ~> (~visible \/ active)

=============================================================================
