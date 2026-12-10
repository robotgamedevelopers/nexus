# No toolkit dialogs (Glenn, 2026-12-05, of the Load dialog, a Prax dialog with a title bar and a close box: "Are there
# any other dialogs that look like the yuck load dialog. I want these to stop being created. They are gross." and "They
# do not match the style of nexus."). Every modal nexus draws is made by the one modal builder, `modalLayer` in
# src/view.cpp: a rounded card centred on the whole window, no title bar, no close box, no buttons, its content the
# rounded modal's (modalCard, configured from window.star _modals) or the selection dialog's (selectionCard). So in
# src/ nothing names Prax's titled dialog (prKitDialog, PrKitDialog, its style), its command palette, or the old
# `dialogCard` over it, and Prax's modal (prKitModal) is called once, inside modalLayer. Each use found is named by its
# file and line. Reads the source tree only.
#
#   cmake -DROOT=<source dir> [-DPLANT=<file> -DWORK=<dir>] -P dialog_guard_scan.cmake
#
# PLANT (the planted case, window_unit_dialog_guard_planted): src/ is copied under WORK with a toolkit dialog planted at
# the end of <file> (a prKitDialog call, and a second prKitModal outside the builder), and the scan of WORK must name
# exactly those two lines of that file, or it fails.

if(DEFINED PLANT)
    file(REMOVE_RECURSE ${WORK})
    file(COPY ${ROOT}/src DESTINATION ${WORK})
    file(READ ${WORK}/${PLANT} text)
    string(REGEX MATCHALL "\n" lines "${text}")
    list(LENGTH lines before)
    file(APPEND ${WORK}/${PLANT}
        "static PrLayoutNode planted(PrKit* kit, PrLayoutNode at) { PrKitDialog d{}; return prKitDialog(kit, at, d, {}); }\n"
        "static PrLayoutNode plantedModal(PrKit* kit, PrLayoutNode at) { return prKitModal(kit, at, {}, {}); }\n")
    math(EXPR first "${before} + 1")
    math(EXPR second "${before} + 2")
    set(EXPECT "${PLANT}:${first};${PLANT}:${second}")
    set(ROOT ${WORK})
endif()

# Prax's titled dialog and its pieces, its command palette, and nexus's old wrapper over the dialog; and Prax's modal.
set(banned prKitDialog PrKitDialog prKitCommandPalette PrKitCommandPalette dialogCard)
file(GLOB_RECURSE sources RELATIVE ${ROOT}
    ${ROOT}/src/*.cpp ${ROOT}/src/*.h ${ROOT}/src/*.mm ${ROOT}/src/*.m ${ROOT}/src/*.c)
list(SORT sources)
set(found "")
set(modals "")
# The line of each place `token` is in the variable named `var`, as <source>:<line>, appended to the list named `out`.
function(lines_of token var source out)
    set(places ${${out}})
    set(rest "${${var}}")
    set(line 1)
    string(LENGTH "${token}" width)
    string(FIND "${rest}" "${token}" at)
    while(at GREATER -1)
        string(SUBSTRING "${rest}" 0 ${at} head)
        string(REGEX MATCHALL "\n" breaks "${head}")
        list(LENGTH breaks count)
        math(EXPR line "${line} + ${count}")
        list(APPEND places "${source}:${line}")
        math(EXPR past "${at} + ${width}")
        string(SUBSTRING "${rest}" ${past} -1 rest)
        string(FIND "${rest}" "${token}" at)
    endwhile()
    set(${out} ${places} PARENT_SCOPE)
endfunction()
foreach(source IN LISTS sources)
    file(READ ${ROOT}/${source} content)
    foreach(token IN LISTS banned)
        lines_of(${token} content ${source} found)
    endforeach()
    lines_of("prKitModal(" content ${source} modals)
endforeach()
list(REMOVE_DUPLICATES found)

# prKitModal: the one call, in src/view.cpp, inside modalLayer (from its signature to the end of its body).
file(READ ${ROOT}/src/view.cpp view)
string(FIND "${view}" "PrLayoutNode modalLayer(" start)
set(builder "")
if(start GREATER -1)
    string(SUBSTRING "${view}" 0 ${start} head)
    string(REGEX MATCHALL "\n" heads "${head}")
    list(LENGTH heads above)
    string(SUBSTRING "${view}" ${start} -1 body)
    string(FIND "${body}" "\n    }\n" end)
    string(SUBSTRING "${body}" 0 ${end} body)
    string(REGEX MATCHALL "\n" bodies "${body}")
    list(LENGTH bodies inside)
    math(EXPR from "${above} + 1")
    math(EXPR to "${above} + 1 + ${inside}")
    foreach(at IN LISTS modals)
        if(at MATCHES "^src/view.cpp:([0-9]+)$")
            if(CMAKE_MATCH_1 GREATER_EQUAL from AND CMAKE_MATCH_1 LESS_EQUAL to AND builder STREQUAL "")
                set(builder ${at})
            endif()
        endif()
    endforeach()
endif()
list(REMOVE_ITEM modals ${builder})
list(APPEND found ${modals})
list(SORT found)

if(DEFINED EXPECT)
    if(NOT found STREQUAL EXPECT)
        message(FATAL_ERROR "dialog guard scan (planted): expected exactly ${EXPECT}, found '${found}': the scan does "
            "not see a toolkit dialog planted in src/")
    endif()
    message(STATUS "dialog guard scan (planted): ${EXPECT} found, as planted")
    return()
endif()
if(builder STREQUAL "")
    string(REPLACE ";" "\n  " names "${found}")
    message(FATAL_ERROR "dialog guard scan: src/view.cpp has no modalLayer calling prKitModal: the one modal builder is "
        "gone; toolkit dialogs:\n  ${names}")
endif()
list(LENGTH found uses)
if(uses GREATER 0)
    string(REPLACE ";" "\n  " names "${found}")
    message(FATAL_ERROR "dialog guard scan: a toolkit dialog outside the one modal builder (Glenn, 2026-12-05: \"I want "
        "these to stop being created. They are gross.\", \"They do not match the style of nexus.\"). Draw it with "
        "modalCard (a question, a note or a field, declared in window.star _modals) or selectionCard (a list), both over "
        "modalLayer in src/view.cpp; AGENTS.md \"No toolkit dialogs\":\n  ${names}")
endif()
message(STATUS "dialog guard scan: no toolkit dialog; prKitModal only in modalLayer (${builder})")
