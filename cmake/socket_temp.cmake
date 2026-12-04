# NEXUS_SOCKET_TEMP: where a test's short directory holding a Unix socket lives, the rule of nexus::socketTempRoot
# (src/socket_temp.h) taken at configure time: TMPDIR on Linux when it is set, absolute and at most 20 bytes (trailing
# slashes dropped), and /tmp otherwise and on Apple, whose TMPDIR is too long for a socket's address. A CI runner's jobs
# write only their own directory (Glenn, 2026-12-03: "jobs write only their own work dir"): the fleet's runners close
# /tmp to them and give them a short TMPDIR of their own, where a test that names /tmp outright is refused.
# tests/build/socket_temp_check.cmake checks this rule against the C++ one's cases.
function(nexus_socket_temp_root tmpdir out)
    set(root "/tmp")
    if(NOT APPLE AND tmpdir MATCHES "^/")
        string(REGEX REPLACE "/+$" "" trimmed "${tmpdir}")
        string(LENGTH "${trimmed}" length)
        if(NOT trimmed STREQUAL "" AND length LESS_EQUAL 20)
            set(root "${trimmed}")
        endif()
    endif()
    set(${out} "${root}" PARENT_SCOPE)
endfunction()

nexus_socket_temp_root("$ENV{TMPDIR}" NEXUS_SOCKET_TEMP)
