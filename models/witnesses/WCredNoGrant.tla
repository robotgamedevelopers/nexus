---------------------------- MODULE WCredNoGrant ----------------------------
\* Reversed witness: a broker that resolves a credential and runs the call with no grant for the repository or host.
\* GrantKept must reject it.
EXTENDS Credentials
=============================================================================
