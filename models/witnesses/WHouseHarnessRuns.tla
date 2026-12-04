------------------------ MODULE WHouseHarnessRuns ------------------------
\* Reversed witness: a test harness's server (NEXUS_HOUSEKEEPING=off) still runs on the timer and for low space, as
\* every test server did until 2026-12-03. UnscheduledAsksOnly must reject it.
EXTENDS MCHousekeeping

Ungated(r, b) == StartBy(r, b, TRUE)

BrokenSpec == Init /\ [][NextWith(Scan, Claim, Ungated)]_vars
=============================================================================
