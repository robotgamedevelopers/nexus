----------------------- MODULE WDrvBusWhileStopping -----------------------
\* Reversed witness: nexus_bus_send writes bus-send without checking that the open turn is being stopped, so an AI the
\* person has stopped still sends. BusGate must reject it.
EXTENDS ClaudeDriver

BrokenBus ==
    /\ phase = "ready"
    /\ bus
    /\ last # 0
    /\ wrote' = <<W("bus-send", last)>>
    /\ UNCHANGED <<driver, ghost>>

BrokenSpec == Init /\ [][NextBusWith(Stop, Apply, Result, Refuse, NotFound, Ask, Secret, BrokenBus)]_vars
=============================================================================
