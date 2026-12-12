-------------------------- MODULE MCConfiguredDirs --------------------------
\* ConfiguredDirs' instance: a home with ~/.ssh and Documents, the AIs' work root, two AIs' directories, a configured
\* directory beside them (its parent written by no AI) and one inside AI a's directory (a can swap it).
EXTENDS ConfiguredDirs

Edges == {
    <<"/h", "/">>, <<"/h/.ssh", "/h">>, <<"/h/Documents", "/h">>, <<"/h/work", "/h">>,
    <<"/h/work/a", "/h/work">>, <<"/h/work/a/cache", "/h/work/a">>, <<"/h/work/b", "/h/work">>,
    <<"/h/work/shared", "/h/work">>
}

MCPaths == {"/"} \cup {e[1] : e \in Edges}

MCParent(p) == IF p = "/" THEN "/" ELSE (CHOOSE e \in Edges : e[1] = p)[2]
=============================================================================
