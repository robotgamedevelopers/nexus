-------------------------- MODULE WDrvBusAfterEnd --------------------------
\* Reversed witness: nexus_bus_send writes bus-send without checking the driver's phase, so a send goes out after the
\* driver has ended (or before its credential check passed). BusGate must reject it.
EXTENDS ClaudeDriver

BrokenBus ==
    /\ bus
    /\ last # 0
    /\ ~stopping
    /\ wrote' = <<W("bus-send", last)>>
    /\ UNCHANGED <<driver, ghost>>

BrokenSpec == Init /\ [][NextBusWith(Stop, Apply, Result, Refuse, NotFound, Ask, Secret, BrokenBus)]_vars
=============================================================================
