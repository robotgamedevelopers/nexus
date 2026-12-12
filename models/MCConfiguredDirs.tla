-------------------------- MODULE MCConfiguredDirs --------------------------
\* ConfiguredDirs' instance: a home with ~/.ssh and ~/.aws, the AIs' work root and a team directory in it holding
\* emma's ais.json directory, emma's registry home on another volume, a configured directory beside them (its parent
\* written by no AI), one inside emma's ais.json directory, one inside her registry home, and one written that holds
\* emma's directory; and the drivers-file lines' directories: a registry directory inside its own line's /h/D, /h/D
\* itself, /h/P written, which holds /h/P/e (its own line's and another's), and /h/Q written, which holds /h/Q/f (its
\* own line's alone, which the other AIs on that line open); and its own directories, /h/M/me, which another AI shares
\* as its directory, /h/N/mine, which no other names, and /h/R/reg, which another AI's registry row names, each under
\* a directory it is configured to write.
EXTENDS ConfiguredDirs

Edges == {
    <<"/h", "/">>, <<"/h/.ssh", "/h">>, <<"/h/.aws", "/h">>, <<"/h/work", "/h">>,
    <<"/h/work/shared", "/h/work">>, <<"/h/work/team", "/h/work">>, <<"/h/work/team/emma", "/h/work/team">>,
    <<"/h/work/team/emma/shared", "/h/work/team/emma">>,
    <<"/h/vol", "/h">>, <<"/h/vol/emma", "/h/vol">>, <<"/h/vol/emma/x", "/h/vol/emma">>,
    <<"/h/D", "/h">>, <<"/h/D/a", "/h/D">>, <<"/h/P", "/h">>, <<"/h/P/e", "/h/P">>, <<"/h/Q", "/h">>,
    <<"/h/Q/f", "/h/Q">>, <<"/h/M", "/h">>, <<"/h/M/me", "/h/M">>, <<"/h/N", "/h">>, <<"/h/N/mine", "/h/N">>,
    <<"/h/R", "/h">>, <<"/h/R/reg", "/h/R">>
}

\* Two drivers-file lines: the AI's own gives /h/D, /h/P/e and /h/Q/f to write; another line gives /h/P/e as well.
MCLineWrites == [l \in {"own", "l2"} |-> IF l = "own" THEN {"/h/D", "/h/P/e", "/h/Q/f"} ELSE {"/h/P/e"}]

MCPaths == {"/"} \cup {e[1] : e \in Edges}

MCParent(p) == IF p = "/" THEN "/" ELSE (CHOOSE e \in Edges : e[1] = p)[2]
=============================================================================
