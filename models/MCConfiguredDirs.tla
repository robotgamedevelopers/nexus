-------------------------- MODULE MCConfiguredDirs --------------------------
\* ConfiguredDirs' instance: a home with ~/.ssh and ~/.aws, the AIs' work root and a team directory in it holding
\* emma's ais.json directory, emma's registry home on another volume, a configured directory beside them (its parent
\* written by no AI), one inside emma's ais.json directory, one inside her registry home, and one written that holds
\* emma's directory.
EXTENDS ConfiguredDirs

Edges == {
    <<"/h", "/">>, <<"/h/.ssh", "/h">>, <<"/h/.aws", "/h">>, <<"/h/work", "/h">>,
    <<"/h/work/shared", "/h/work">>, <<"/h/work/team", "/h/work">>, <<"/h/work/team/emma", "/h/work/team">>,
    <<"/h/work/team/emma/shared", "/h/work/team/emma">>,
    <<"/h/vol", "/h">>, <<"/h/vol/emma", "/h/vol">>, <<"/h/vol/emma/x", "/h/vol/emma">>
}

MCPaths == {"/"} \cup {e[1] : e \in Edges}

MCParent(p) == IF p = "/" THEN "/" ELSE (CHOOSE e \in Edges : e[1] = p)[2]
=============================================================================
