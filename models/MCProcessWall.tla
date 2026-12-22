--------------------------- MODULE MCProcessWall ---------------------------
\* The process wall's instance: a macOS machine's top of the tree, a home directory with a private folder and the
\* AIs' work root, the data volume's firmlink to it, a network volume, and the system roots the wall grants.
\* SystemRoots is the code's list, entry for entry: tools/sandbox profile.go darwinRoots
\* (TestDarwinRootsAreTheModels), the Claude driver's kSystemReads (wall.test.ts) and
\* policy/rules/server/wall.star SYSTEM_READS (tests/policy/wall.cpp). A change to one is a change to all four.
EXTENDS ProcessWall

MCSystemRoots == {
    "/usr", "/bin", "/sbin", "/opt/homebrew", "/opt/local",
    "/System/Library", "/System/Cryptexes", "/System/Volumes/Preboot/Cryptexes", "/System/iOSSupport", "/System/DriverKit",
    "/Library/Developer", "/Library/Frameworks", "/Library/Apple", "/Library/Java",
    "/Library/Preferences/com.apple.dt.Xcode.plist",
    "/private/etc", "/private/var/select", "/private/var/db/timezone", "/dev",
    "/private/var/run/com.apple.security.cryptexd/mnt"
}

\* Each directory and its parent.
Edges == {
    <<"/usr", "/">>, <<"/bin", "/">>, <<"/sbin", "/">>, <<"/dev", "/">>,
    <<"/opt", "/">>, <<"/opt/homebrew", "/opt">>, <<"/opt/local", "/opt">>,
    <<"/System", "/">>, <<"/System/Library", "/System">>, <<"/System/Cryptexes", "/System">>,
    <<"/System/iOSSupport", "/System">>, <<"/System/DriverKit", "/System">>,
    <<"/System/Volumes", "/System">>, <<"/System/Volumes/Preboot", "/System/Volumes">>,
    <<"/System/Volumes/Preboot/Cryptexes", "/System/Volumes/Preboot">>,
    <<"/System/Volumes/Data", "/System/Volumes">>,
    <<"/System/Volumes/Data/Users", "/System/Volumes/Data">>,
    <<"/System/Volumes/Data/Users/h", "/System/Volumes/Data/Users">>,
    <<"/System/Volumes/Data/Users/h/Music", "/System/Volumes/Data/Users/h">>,
    <<"/System/Volumes/Data/home", "/System/Volumes/Data">>,
    <<"/Library", "/">>, <<"/Library/Developer", "/Library">>, <<"/Library/Frameworks", "/Library">>,
    <<"/Library/Apple", "/Library">>, <<"/Library/Java", "/Library">>, <<"/Library/Bluetooth", "/Library">>,
    <<"/Library/Preferences", "/Library">>, <<"/Library/Preferences/com.apple.dt.Xcode.plist", "/Library/Preferences">>,
    <<"/private", "/">>, <<"/private/etc", "/private">>, <<"/private/tmp", "/private">>,
    <<"/private/var", "/private">>, <<"/private/var/select", "/private/var">>, <<"/private/var/db", "/private/var">>,
    <<"/private/var/db/timezone", "/private/var/db">>,
    <<"/private/var/run", "/private/var">>, <<"/private/var/run/sudo", "/private/var/run">>,
    <<"/private/var/run/com.apple.security.cryptexd", "/private/var/run">>,
    <<"/private/var/run/com.apple.security.cryptexd/codex.system", "/private/var/run/com.apple.security.cryptexd">>,
    <<"/private/var/run/com.apple.security.cryptexd/mnt", "/private/var/run/com.apple.security.cryptexd">>,
    <<"/private/var/run/com.apple.security.cryptexd/mnt/com.apple.MobileAsset.MetalToolchain-v1", "/private/var/run/com.apple.security.cryptexd/mnt">>,
    <<"/Users", "/">>, <<"/Users/h", "/Users">>, <<"/Users/h/Music", "/Users/h">>, <<"/Users/h/Pictures", "/Users/h">>,
    <<"/Users/h/NexusWorkspaces", "/Users/h">>, <<"/Users/h/NexusWorkspaces/ai", "/Users/h/NexusWorkspaces">>,
    <<"/Users/h/NexusWorkspaces/ai/work", "/Users/h/NexusWorkspaces/ai">>,
    <<"/Users/h/NexusWorkspaces/other", "/Users/h/NexusWorkspaces">>,
    <<"/Volumes", "/">>, <<"/Volumes/net", "/Volumes">>
}

MCPaths == {"/"} \cup {e[1] : e \in Edges}

MCParent(p) == IF p = "/" THEN "/" ELSE (CHOOSE e \in Edges : e[1] = p)[2]

\* The firmlink: the data volume's Users is /Users.
Firm == {
    <<"/System/Volumes/Data/Users", "/Users">>, <<"/System/Volumes/Data/Users/h", "/Users/h">>,
    <<"/System/Volumes/Data/Users/h/Music", "/Users/h/Music">>
}

MCCanon(p) == IF \E f \in Firm : f[1] = p THEN (CHOOSE f \in Firm : f[1] = p)[2] ELSE p

MCPrivate == {"/Users/h/Music", "/Users/h/Pictures", "/System/Volumes/Data/home", "/Volumes/net", "/Library/Bluetooth",
    "/private/var/run/sudo", "/private/var/run/com.apple.security.cryptexd/codex.system"}

\* find /, find ~, find ../.. from the AI's directory, ls /Users, ls /Volumes, find on the firmlink, a private folder by
\* name, and the AI's own directory.
MCStarts == {"/", "/Users/h", "/Users/h/NexusWorkspaces", "/Users", "/Volumes", "/Library", "/System/Volumes/Data",
    "/Users/h/Music", "/Users/h/NexusWorkspaces/ai", "/private/var/run"}
=============================================================================
