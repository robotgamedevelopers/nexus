---------------------------- MODULE CoreOverlay ----------------------------
(***************************************************************************)
(* When the overlay shows and hides, and who has the keyboard: the real    *)
(* core/window Overlay (window/overlay.h) with its rules                   *)
(* (window/overlay_rules.h), the platform's window and the OS around it.   *)
(* From v1.0.80's models/Overlay.tla, with two states v1's walk could not  *)
(* reach because it drove the rules without the code that carries them     *)
(* out:                                                                    *)
(*                                                                         *)
(*   veiled   a show is on the screen unseen, waiting for nexus's frame    *)
(*   fading   the hotkey's hide is still on the screen, fading out         *)
(*                                                                         *)
(*   visible  the window is shown (Overlay::visible: not while fading)     *)
(*   active   it has the keyboard (Overlay::active)                        *)
(*   keyed    it has had the keyboard since it was last shown              *)
(*   armed    the key check after a show is pending                        *)
(*   prior    the app the person was in before the show has the keyboard   *)
(*   last     history: the input just handled and the act answered         *)
(*                                                                         *)
(* v1's `held` (a window Prax had not opened yet) is gone: core makes the  *)
(* window itself, and holds it from the start.                             *)
(***************************************************************************)
EXTENDS TLC

CONSTANT HasHotkey   \* FALSE: another program has the hotkey, so no press can bring a hidden overlay back

VARIABLES visible, active, keyed, armed, veiled, fading, prior, last

vars == <<visible, active, keyed, armed, veiled, fading, prior, last>>
state == <<visible, active, keyed, armed, veiled, fading, prior>>

Acts == {"None", "Show", "Hide"}
Ops == {"init", "hotkey", "present", "escape", "observe", "keycheck", "switch", "reveal", "fadeend",
        "lose", "click", "restore"}

Did(op, a) == last' = [op |-> op, act |-> a]

TypeOK ==
    /\ visible \in BOOLEAN /\ active \in BOOLEAN /\ keyed \in BOOLEAN /\ armed \in BOOLEAN
    /\ veiled \in BOOLEAN /\ fading \in BOOLEAN /\ prior \in BOOLEAN
    /\ last \in [op : Ops, act : Acts]

Init ==
    /\ visible = FALSE /\ active = FALSE /\ keyed = FALSE /\ armed = FALSE
    /\ veiled = FALSE /\ fading = FALSE /\ prior = TRUE
    /\ last = [op |-> "init", act |-> "None"]

\* The OS answers a request for the keyboard, or not (`granted`), and arms the check that it came.
GiveKeyboard(granted) ==
    /\ active' = granted
    /\ prior' = (prior /\ ~granted)
    /\ armed' = TRUE

\* Overlay::show. Off the screen: ordered in unseen, without the keyboard. On the screen (shown without the keyboard, or
\* fading out): it is seen already, and asks for the keyboard at once.
ShowWith(veil) ==
    /\ visible' = TRUE
    /\ fading' = FALSE
    /\ keyed' = FALSE
    /\ IF veil /\ ~visible /\ ~fading
          THEN veiled' = TRUE /\ UNCHANGED <<active, armed, prior>>
          ELSE veiled' = FALSE /\ \E granted \in BOOLEAN : GiveKeyboard(granted)

Show == ShowWith(TRUE)

\* Overlay::hide. An overlay that has the keyboard gives it back to the app from before when `giveBack`; one that has
\* lost it leaves it where it went. Only the hotkey's hide may fade.
HideWith(fades, giveBack) ==
    /\ visible' = FALSE /\ active' = FALSE /\ keyed' = FALSE /\ armed' = FALSE /\ veiled' = FALSE
    /\ fading' \in (IF fades /\ ~veiled THEN BOOLEAN ELSE {FALSE})
    /\ prior' = (prior \/ (active /\ giveBack))

Hide(fades) == HideWith(fades, TRUE)

\* The hotkey (Overlay::hotkey): a press while a show waits for its frame cancels it.
Hotkey ==
    /\ HasHotkey
    /\ LET a == IF veiled \/ (visible /\ active) THEN "Hide" ELSE "Show" IN
       /\ IF a = "Hide" THEN Hide(TRUE) ELSE Show
       /\ Did("hotkey", a)

\* A show that is not the hotkey's (Overlay::present).
Present ==
    /\ ~veiled /\ ~active
    /\ Show
    /\ Did("present", "Show")

Escape ==
    /\ IF visible THEN Hide(FALSE) /\ Did("escape", "Hide") ELSE UNCHANGED state /\ Did("escape", "None")

\* The OS's app switcher, or a listed launcher opening (Overlay::note_switched_away, then the frame): a hand-off, so
\* nexus gives no keyboard back.
Switch ==
    /\ IF visible THEN HideWith(FALSE, FALSE) /\ Did("switch", "Hide") ELSE UNCHANGED state /\ Did("switch", "None")

\* A frame of a shown overlay (Overlay::frame). None while a show waits for its frame.
Observe ==
    /\ visible /\ ~veiled
    /\ IF ~active /\ keyed
          THEN Hide(FALSE) /\ Did("observe", "Hide")
          ELSE keyed' = active /\ UNCHANGED <<visible, active, armed, veiled, fading, prior>> /\ Did("observe", "None")

\* The check fires once per show. With no hotkey a refused show stays: hidden, it would be gone for good.
KeyCheck ==
    /\ armed
    /\ IF visible /\ ~active /\ HasHotkey
          THEN Hide(FALSE) /\ Did("keycheck", "Hide")
          ELSE /\ armed' = FALSE /\ keyed' = (visible /\ active)
               /\ UNCHANGED <<visible, active, veiled, fading, prior>>
               /\ Did("keycheck", "None")

\* nexus's own frame, asked for after the show, is on the window (Overlay::frame_ready).
Reveal ==
    /\ veiled
    /\ veiled' = FALSE
    /\ \E granted \in BOOLEAN : GiveKeyboard(granted)
    /\ UNCHANGED <<visible, keyed, fading>>
    /\ Did("reveal", "None")

FadeEnd ==
    /\ fading
    /\ fading' = FALSE
    /\ UNCHANGED <<visible, active, keyed, armed, veiled, prior>>
    /\ Did("fadeend", "None")

\* The OS. Lose: the keyboard goes to another app, which may be the one from before.
Lose ==
    /\ active
    /\ active' = FALSE
    /\ prior' \in BOOLEAN
    /\ UNCHANGED <<visible, keyed, armed, veiled, fading>>
    /\ Did("lose", "None")

\* An unseen window takes no click.
Click ==
    /\ visible /\ ~active /\ ~veiled
    /\ active' = TRUE /\ prior' = FALSE
    /\ UNCHANGED <<visible, keyed, armed, veiled, fading>>
    /\ Did("click", "None")

\* Focus protection takes back a keyboard lost without the person's doing; the OS may refuse.
Restore ==
    /\ visible /\ ~active /\ ~veiled /\ keyed
    /\ active' = TRUE /\ prior' = FALSE
    /\ UNCHANGED <<visible, keyed, armed, veiled, fading>>
    /\ Did("restore", "None")

\* A witness passes its broken action in place of the real one.
NextWith(H, E, O, K, S, R) ==
    H \/ E \/ O \/ K \/ S \/ R \/ Present \/ FadeEnd \/ Lose \/ Click \/ Restore

Next == NextWith(Hotkey, Escape, Observe, KeyCheck, Switch, Reveal)

\* Frames come, so what a frame does is done: the reveal, the end of a fade, the look at the keyboard and the check.
Spec == Init /\ [][Next]_vars /\ WF_vars(Observe) /\ WF_vars(KeyCheck) /\ WF_vars(Reveal) /\ WF_vars(FadeEnd)

-----------------------------------------------------------------------------
KeyedOnlyVisible == keyed => visible
NoKeyWhileHidden == active => visible
\* The keyboard is never given to a window nobody can see.
NoKeyWhileVeiled == veiled => visible /\ ~active
FadingIsHidden == fading => ~visible
OneKeyboard == ~(active /\ prior)
UnkeyedIsChecked == HasHotkey /\ visible /\ ~keyed => armed \/ veiled
SwitchedIsHidden == last.op = "switch" => ~visible

HotkeyShows == [][last'.op = "hotkey" /\ ~(visible /\ active) /\ ~veiled => visible' /\ last'.act = "Show"]_vars
HotkeyHides == [][last'.op = "hotkey" /\ ((visible /\ active) \/ veiled) => ~visible']_vars
EscapeHides == [][last'.op = "escape" => ~visible']_vars
NoHideWhileActive == [][last'.op \in {"observe", "keycheck"} /\ active => visible' = visible]_vars
NoHideBeforeKey == [][last'.op = "observe" /\ ~keyed => visible' = visible]_vars
LossHides == [][last'.op = "observe" /\ visible /\ keyed /\ ~active => ~visible']_vars
RefusedShowHides == [][last'.op = "keycheck" /\ visible /\ ~active /\ HasHotkey => ~visible']_vars
RefusedShowStays == [][last'.op = "keycheck" /\ ~HasHotkey => visible' = visible]_vars
\* A hide of the overlay that has the keyboard gives it back to the app from before, with no click. Not the switcher's.
HideReturnsKeyboard == [][last'.act = "Hide" /\ last'.op # "switch" /\ active => prior']_vars
SwitchKeepsKeyboard == [][last'.op = "switch" => prior' = prior]_vars
\* A hide of an overlay that has lost the keyboard leaves it where it went.
HideKeepsOthers == [][last'.act = "Hide" /\ ~active => prior' = prior]_vars

\* The overlay never stands over other apps without the keyboard for good.
NeverStranded == (HasHotkey /\ visible /\ ~active) ~> (~visible \/ active)
=============================================================================
