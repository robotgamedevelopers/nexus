------------------------- MODULE WSupSwitchIntoTurn -------------------------
\* Reversed witness: the person's switch of account tells the AI to go on whatever runs or waits: with a turn open (the
\* prompt then waits behind the turn and is sent after it, a second "please continue" for work that was going on) or
\* with the person's prompt or the server's own already waiting. Its cfg replaces SwitchWhen with AnySwitch, any change
\* of account. SwitchContinues must reject it.
EXTENDS MCSupervisor
=============================================================================
