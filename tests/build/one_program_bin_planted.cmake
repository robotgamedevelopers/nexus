# build_unit_one_program_bin_detects: one_program_bin_check.cmake's reversed witness. A planted bin/ with the program,
# a Go helper as a link to it (as it ships) and another Go helper as a program of its own (as nexus-sprint shipped
# before it was folded): the check must fail, naming that one alone.
#   cmake -DWORK=<a scratch folder> -DCHECK=<one_program_bin_check.cmake> -P one_program_bin_planted.cmake
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/bin")
file(WRITE "${WORK}/bin/nexus" "#!/bin/sh\nexit 0\n")
file(WRITE "${WORK}/bin/nexus-sprint" "#!/bin/sh\nexit 0\n")
file(WRITE "${WORK}/bin/nexus-sprint.LICENSE" "MIT\n")
file(CHMOD "${WORK}/bin/nexus" "${WORK}/bin/nexus-sprint" FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
file(CREATE_LINK nexus "${WORK}/bin/nexus-reserve" SYMBOLIC)
set(BIN "${WORK}/bin")
include("${CHECK}")
