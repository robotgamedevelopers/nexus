# `nexus policy <verb>` in the one program, and nexus-policy, its link (src/launch_mode.h): both preview and apply,
# with the same answers, and an unknown verb refused with the usage and exit 1 (docs/builds.md "One program").
#
#   cmake -DPROGRAM=<the one program> -DLINK=<build>/nexus-policy -DRULES=<policy/rules> -DROOT=<dir> -P one_program.cmake

file(REMOVE_RECURSE "${ROOT}")
file(MAKE_DIRECTORY "${ROOT}/word" "${ROOT}/link")
file(WRITE "${ROOT}/zoom.json" "{\"current\":0,\"delta\":1,\"min\":-3,\"max\":4}")

foreach(form IN ITEMS word link)
    if(form STREQUAL "word")
        set(run "${PROGRAM}" policy)
    else()
        set(run "${LINK}")
    endif()
    execute_process(COMMAND ${run} preview client "${RULES}" text_zoom INPUT_FILE "${ROOT}/zoom.json"
        RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT status EQUAL 0 OR NOT out STREQUAL "1\n")
        message(FATAL_ERROR "${form}: preview said status ${status}, out \"${out}\", err \"${err}\"; expected 1")
    endif()
    execute_process(COMMAND ${run} apply client "${RULES}" "${ROOT}/${form}"
        RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT status EQUAL 0 OR NOT out MATCHES "^Applied client policy to .*policy.bundle.json\n$"
            OR NOT EXISTS "${ROOT}/${form}/policy.bundle.json")
        message(FATAL_ERROR "${form}: apply said status ${status}, out \"${out}\", err \"${err}\"")
    endif()
    execute_process(COMMAND ${run} show client RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT status EQUAL 1 OR NOT out STREQUAL "" OR NOT err MATCHES "^nexus policy: usage: nexus policy preview")
        message(FATAL_ERROR "${form}: an unknown verb said status ${status}, out \"${out}\", err \"${err}\"")
    endif()
endforeach()
file(READ "${ROOT}/word/policy.bundle.json" by_word)
file(READ "${ROOT}/link/policy.bundle.json" by_link)
if(NOT by_word STREQUAL by_link)
    message(FATAL_ERROR "the word and the link applied different bundles")
endif()
file(REMOVE_RECURSE "${ROOT}")
message(STATUS "one_program: nexus policy and nexus-policy preview, apply and refuse alike")
