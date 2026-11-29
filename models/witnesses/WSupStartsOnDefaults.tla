------------------------- MODULE WSupStartsOnDefaults -------------------------
\* Reversed witness: the server before t-takeover-no-interrupt. A driver starts on the harness's defaults, and the
\* session's model reaches it only by a settings line before its first send, which Claude applies as the person's
\* /model and shows in the conversation: every driver started again (each handover) looks like the person switching
\* models. StartsOnSetting must reject it.
EXTENDS MCSupervisor

OnDefaults(x) == LET y == StartDriver(x) IN IF y.procs > x.procs THEN [y EXCEPT !.told = Default] ELSE y
StartOld(x) == WriteNext(OnDefaults(Retire(Take(x))))

BrokenSpec == Init /\ [][NextAdvance(StartOld)]_vars
=============================================================================
