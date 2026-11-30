------------------------ MODULE WSupAdoptKeepsWeaker ------------------------
\* Reversed witness: the code before Supervisor::adopted. A swap hands the image swapped to a turn running on a driver
\* started without the limit, and that image reads the AI limited now: the adoption takes the limit and holds the turn to
\* nothing (no stop, no advance), so the turn runs on unlimited for as long as it takes. NeverWeaker must reject it.
EXTENDS MCSupervisor

AdoptAsBefore(x, v) == [x EXCEPT !.lim = v]

BrokenSpec == Init /\ [][NextCore(Prompt, QueuePrompt, Stop, Message, Exit, Timeout, Restart, SetSetting, SetAccount,
                                  SetPlace) \/ \E v \in BOOLEAN : SetLimitWith(AdoptAsBefore, v)]_vars
=============================================================================
