------------------------------ MODULE MCHello ------------------------------
\* Hello.tla on six releases, as the design law has nexus's history run from here: format 5's first build (sign-in),
\* a later build of 5 that adds nothing a server must act on, the first of 6, whose servers carry out every kind a
\* window sends (the last ones, View and TakeQueue, here its additions), a build of 6 that adds nothing (its Hello names
\* schema's build version, which reads through), the first of 7 (a queue over several frames, which reads through:
\* no kind added, so its window's floor stays 6 and it links with a server of 6 at 6), and a build of 7 whose server's
\* floor is 6 (2026-12-01: the windows of 1 to 5 retired, refused in one line that names the window). The design law
\* holds (ASSUME Law).
EXTENDS Hello

MCReleases == 1..6
MCProto == [r \in MCReleases |-> CASE r <= 2 -> 5 [] r <= 4 -> 6 [] OTHER -> 7]
MCWFloor == [r \in MCReleases |-> IF r <= 2 THEN 5 ELSE 6]
MCSFloor == [r \in MCReleases |-> IF r <= 5 THEN 1 ELSE 6]
MCAdds == [r \in MCReleases |-> CASE r = 1 -> {"send", "signin"}
                                  [] r = 3 -> {"view", "takequeue"}
                                  [] OTHER -> {}]

ASSUME Law
=============================================================================
