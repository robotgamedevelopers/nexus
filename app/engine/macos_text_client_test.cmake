# Stop at the missing pair file, before any network or driver activity.
string(RANDOM LENGTH 16 ALPHABET "0123456789abcdef" suffix)
set(state "${CMAKE_CURRENT_BINARY_DIR}/nexus-travel-${suffix}")
file(MAKE_DIRECTORY "${state}")
file(WRITE "${state}/input" "/help\n")
function(check_travel expected)
    execute_process(
        COMMAND "${NEXUS_APP}" text-client --state-dir "${state}" --connect-file "${state}/missing"
                --host 127.0.0.1 --gateway-port 40210 ${ARGN}
        INPUT_FILE "${state}/input"
        OUTPUT_VARIABLE output ERROR_VARIABLE errors RESULT_VARIABLE result TIMEOUT 5)
    string(FIND "${errors}" "${expected}" found)
    if(NOT result STREQUAL "2" OR found EQUAL -1 OR NOT output STREQUAL "")
        file(REMOVE_RECURSE "${state}")
        message(FATAL_ERROR "Expected ${expected} (${result})\n${output}\n${errors}")
    endif()
endfunction()
check_travel("text-client requires --text-session" --read-latest)
foreach(invalid IN ITEMS 0 -1 18446744073709551616 1abc)
    check_travel("invalid --text-session" --text-session ${invalid})
endforeach()
foreach(invalid IN ITEMS 1023 65535 -1 4abc)
    check_travel("invalid --gateway-port" --gateway-port ${invalid} --text-session 1)
endforeach()
foreach(port IN ITEMS 1024 65534)
    check_travel("read_file ${state}/missing" --gateway-port ${port} --text-session 1 --read-latest)
endforeach()
check_travel("expected one plain text prompt" --text-session 1)
# Read-latest must ignore the invalid prompt and proceed to pairing.
check_travel("read_file ${state}/missing" --text-session 1 --read-latest)
file(WRITE "${state}/input" "flight-check\n")
check_travel("read_file ${state}/missing" --text-session 1)
file(REMOVE_RECURSE "${state}")
