------------------------------ MODULE MCHello ------------------------------
\* Hello.tla on four releases, as the design law has nexus's history run from here: format 5's first build (sign-in),
\* a later build of 5 that adds nothing a server must act on, the first of 6, whose servers carry out every kind a
\* window sends (the last ones, View and TakeQueue, here its additions), and this build of 6, which adds nothing (its
\* Hello names schema's build version, which reads through). The design law holds (ASSUME Law).
EXTENDS Hello

MCReleases == 1..4
MCProto == [r \in MCReleases |-> IF r <= 2 THEN 5 ELSE 6]
MCWFloor == MCProto
MCSFloor == [r \in MCReleases |-> 1]
MCAdds == [r \in MCReleases |-> CASE r = 1 -> {"send", "signin"}
                                  [] r = 3 -> {"view", "takequeue"}
                                  [] OTHER -> {}]

ASSUME Law
=============================================================================
