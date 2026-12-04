---------------------------- MODULE WCredDefaultFirst ----------------------------
\* Reversed witness: a broker that takes the default before the AI's own entry, so an AI's own login is never used while a default exists.
\* OwnThenDefault must reject it.
EXTENDS Credentials
=============================================================================
