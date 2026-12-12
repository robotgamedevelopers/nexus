------------------------------ MODULE WSupSlowRed ------------------------------
\* Reversed witness: a deadline that passes (no hello, a stopped turn not ended) ends the driver as a failed one
\* (SlowStep <- SlowAsFailure, the code before 2026-12-12): crashed, red, a failed start toward the hold. SlowAddsNoRed
\* must reject it (Glenn, 2026-12-12: "We shouldn't be red because we are overloaded. We should just be slower.").
EXTENDS MCSupervisor
=============================================================================
