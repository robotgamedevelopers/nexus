---------------------------- MODULE WCredAnyIdent ----------------------------
\* Reversed witness: a broker that takes the AI's own ssh identity whatever host it is for, rather than the first that is for the host.
\* IdentForHost must reject it.
EXTENDS Credentials
=============================================================================
