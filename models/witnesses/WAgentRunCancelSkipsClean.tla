------------------------ MODULE WAgentRunCancelSkipsClean ------------------------
\* Reversed witness: a cancel that ends a nexus_agent run at once, as killing its supervisor would, without the
\* cleanup that removes the run's private home and its credential. DoneMeansClean must reject it.
EXTENDS AgentRun
=============================================================================
