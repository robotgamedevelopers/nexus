--------------------------- MODULE MCHousekeeping ---------------------------
\* The instances of Housekeeping.tla: four directories, one of each that matters. b is a build tree under a managed
\* root (it stands for every class made again), g a clone under it, s a source tree under it (an AI's memory, its
\* cairns, a repository's files: no class), and o a build tree outside every managed root.
EXTENDS Housekeeping

MCDirs == {"b", "g", "s", "o"}
MCKind == [d \in MCDirs |-> CASE d = "b" -> "build" [] d = "g" -> "clone" [] d = "s" -> "source" [] OTHER -> "build"]
MCManaged == [d \in MCDirs |-> d # "o"]
=============================================================================
