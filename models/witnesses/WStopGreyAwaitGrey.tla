------------------------- MODULE WStopGreyAwaitGrey -------------------------
\* Reversed witness: the server before 2026-12-12, where an AI that sent another AI a message and ended its turn to
\* wait for the reply showed grey, as if it waited on the person (Glenn, 2026-12-12: "When you are waiting for her
\* reply, you should not have a grey pip, but a blue one."). AwaitShowsBlue must reject it.
EXTENDS StopGrey
=============================================================================
