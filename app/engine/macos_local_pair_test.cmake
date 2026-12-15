# Launch the real application pair with a unique, empty durable state directory.
string(RANDOM LENGTH 16 ALPHABET "0123456789abcdef" suffix)
set(state_dir "${CMAKE_CURRENT_BINARY_DIR}/nexus-local-pair-${suffix}")
file(MAKE_DIRECTORY "${state_dir}")
execute_process(
    COMMAND "${NEXUS_APP}" --headless --once --state-dir "${state_dir}"
    OUTPUT_VARIABLE output
    ERROR_VARIABLE errors
    RESULT_VARIABLE result
    TIMEOUT 25)
set(store_opened FALSE)
if(IS_DIRECTORY "${state_dir}/store")
    set(store_opened TRUE)
endif()
file(REMOVE_RECURSE "${state_dir}")
if(NOT result STREQUAL "0" OR NOT store_opened OR
   NOT output MATCHES "bidirectional local sync and child IOSurface")
    message(FATAL_ERROR "Local application pair failed (${result}, store ${store_opened})\n${output}\n${errors}")
endif()
