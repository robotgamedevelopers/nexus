# One TLC run, shared by tests/model/tlc.cmake and tests/store/tlc.cmake. In: java, jar, WORK, WORKERS, tlc_jvm and
# tlc_workers (tlc-workers.cmake), CAP and cap_arg, tlc_args (TLC's arguments after tlc2.TLC). Out: rc and out (TLC's
# exit code and its output, stdout and stderr together).
#
# With NEXUS_TLC_SERVER set (a directory tests/model/tlc_server.py start filled with slots), a light check (WORKERS 2
# or fewer: the flags a slot runs with) runs in a slot's JVM, which saves the JVM's start: on 40 reversed witnesses,
# 979 ms a check against 1,358 in a JVM of its own (tests/model/TlcServer.java). A slot that cannot take the check
# (gone, or none started) says why here, and the check runs in a JVM of its own as without the server.

set(rc "")
if(NOT "$ENV{NEXUS_TLC_SERVER}" STREQUAL "" AND NOT WORKERS GREATER 2)
    find_program(tlc_python3 python3)
    if(NOT tlc_python3)
        message(FATAL_ERROR "NEXUS_TLC_SERVER is set and no python3 is on PATH for tests/model/tlc_server.py")
    endif()
    execute_process(
        COMMAND "${tlc_python3}" "${CMAKE_CURRENT_LIST_DIR}/tlc_server.py" check "$ENV{NEXUS_TLC_SERVER}" "${WORK}"
                ${CAP} ${tlc_args}
        WORKING_DIRECTORY "${WORK}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE server_err ${cap_arg})
    if(rc EQUAL 200)
        message("TLC server: ${server_err}TLC server: so this check runs in a JVM of its own")
        set(rc "")
    else()
        string(APPEND out "${server_err}")
    endif()
endif()
if(rc STREQUAL "")
    execute_process(
        COMMAND "${java}" ${tlc_jvm} "-Djava.io.tmpdir=${WORK}/tmp" -cp "${jar}" tlc2.TLC ${tlc_args}
        WORKING_DIRECTORY "${WORK}"
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE out ${cap_arg})
endif()
