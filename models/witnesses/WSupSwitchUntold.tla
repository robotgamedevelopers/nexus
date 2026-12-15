-------------------------- MODULE WSupSwitchUntold --------------------------
\* Reversed witness: the person switches the session to another account with nothing running and nothing waiting, and
\* the server writes nothing to tell the AI to go on, as the code did before 2026-12-04 (the AI that ran out of credits
\* sat stopped on the new account until the person typed). Its cfg replaces SwitchTold with FALSE. SwitchContinues must
\* reject it.
EXTENDS MCSupervisor
=============================================================================
