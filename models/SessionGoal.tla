----------------------------- MODULE SessionGoal -----------------------------
\* A session's goal (docs/goals.md; src/sync/hub.cpp Hub::applyMessage, Hub::serveGoals, Hub::goalReported).
\* Per harness (Glenn, 2026-12-02: "Per-harness. Goals are supposed to use the native goal support, and only do it via
\* text, if the harness doesn't have goal"): `native` says the session's harness has its own goal (Responder::nativeGoal).
\* `active` is what the window shows. It never claims a goal the AI does not have (Glenn, 2026-12-02: "Advertising a
\* goal feature and drawing it in big gold bar ... then it does nothding... is pretty lame"): a text goal is active only
\* once its text reached the driver (Set, not Drop), a native goal only once the harness said it holds it (Held).
\* due = 0 with a goal active: the harness holds it, and Nexus never repeats it (Tick).
EXTENDS Naturals
CONSTANT Interval
VARIABLE active, due, sends, native
vars == <<active, due, sends, native>>
Init == /\ active = FALSE /\ due = 0 /\ sends = 0 /\ native = FALSE
\* The text path: the literal text goes now, and again every Interval.
Set(now) == /\ ~native /\ active' = TRUE /\ due' = now + Interval /\ sends' = sends + 1 /\ UNCHANGED native
\* A set whose text the driver refused (no driver, the AI not listed): shown as sent and refused, never as a goal.
Drop == /\ sends' = sends + 1 /\ UNCHANGED <<active, due, native>>
Off == /\ ~native /\ active' = FALSE /\ due' = 0 /\ UNCHANGED <<sends, native>>
\* The native path: the harness's own command goes; nothing shows until the harness answers.
Ask == /\ native /\ sends' = sends + 1 /\ UNCHANGED <<active, due, native>>
Held == /\ native /\ active' = TRUE /\ due' = 0 /\ UNCHANGED <<sends, native>>
\* The harness's own clear goes, and the goal shows until the harness says it is cleared.
Cleared == /\ native /\ active /\ active' = FALSE /\ due' = 0 /\ sends' = sends + 1 /\ UNCHANGED native
Refused == /\ native /\ UNCHANGED vars
\* The session's harness changes kind, with no goal active.
Switch == /\ ~active /\ native' = ~native /\ UNCHANGED <<active, due, sends>>
Tick(now, pending) == IF active /\ due # 0 /\ now >= due
    THEN /\ UNCHANGED <<active, native>> /\ due' = now + Interval /\ sends' = sends + IF pending THEN 0 ELSE 1
    ELSE UNCHANGED vars
Step(event, now, pending) == CASE event = "set" -> Set(now)
    [] event = "drop" -> Drop
    [] event = "off" -> Off
    [] event = "ask" -> Ask
    [] event = "held" -> Held
    [] event = "cleared" -> Cleared
    [] event = "refused" -> Refused
    [] event = "switch" -> Switch
    [] event = "tick" -> Tick(now, pending)
    [] event = "restart" -> UNCHANGED vars
    [] OTHER -> UNCHANGED vars
\* Never a goal shown with no reminder coming unless the harness holds it, nor a native goal with a deadline.
Honest == /\ (active /\ ~native) => due > 0
          /\ (active /\ native) => due = 0
=============================================================================
