-------------------------- MODULE MCConfiguredDirs --------------------------
\* ConfiguredDirs' instance: a home with ~/.ssh, ~/.aws and Documents, the AIs' work root, AIs' directories, a
\* configured directory beside them (its parent written by no AI), one inside AI a's directory (a can swap it, and both
\* lists know a's), and one inside emma's ais.json directory, which only the server knows: her registry home is on
\* another volume. One inside AI a's memory directory (/h/work/mem/notes), which a writes and the server lists. And b's own directory with a directory b is configured to write beside it (/h/work/own): the
\* directories b is granted to write (OwnRoots).
EXTENDS ConfiguredDirs

Edges == {
    <<"/h", "/">>, <<"/h/.ssh", "/h">>, <<"/h/Documents", "/h">>, <<"/h/work", "/h">>,
    <<"/h/work/a", "/h/work">>, <<"/h/work/a/cache", "/h/work/a">>, <<"/h/work/b", "/h/work">>,
    <<"/h/work/shared", "/h/work">>, <<"/h/work/emma", "/h/work">>, <<"/h/work/emma/shared", "/h/work/emma">>,
    <<"/h/.aws", "/h">>, <<"/h/vol", "/h">>, <<"/h/vol/emma", "/h/vol">>, <<"/h/work/own", "/h/work">>,
    <<"/h/work/mem", "/h/work">>, <<"/h/work/mem/notes", "/h/work/mem">>
}

MCPaths == {"/"} \cup {e[1] : e \in Edges}

MCParent(p) == IF p = "/" THEN "/" ELSE (CHOOSE e \in Edges : e[1] = p)[2]
=============================================================================
