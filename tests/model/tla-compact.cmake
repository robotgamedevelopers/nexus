# The modules a trace check's walk wrote, each above 100 kB written so that every value it repeats is written once
# (tests/model/tla_compact.py says how; the module defines the same values). Shared by tests/model/tlc.cmake and
# tests/store/tlc.cmake. In: compact_files, the walk's modules. A walk writes the code's whole state at every step,
# and SANY's parse of that text was most of a trace check's time: tlc_signin_trace_seed_1's 6.8 MB module took 13.0 s
# to check as written and 2.7 s compacted (1.4 s of it the compaction), with the same 801 distinct states and verdict.
# A definition it does not read as a value is kept as written; a module whose shape it does not read fails the check.

foreach(compact_file IN LISTS compact_files)
    if(NOT EXISTS "${compact_file}")
        continue()
    endif()
    file(SIZE "${compact_file}" compact_size)
    if(compact_size LESS_EQUAL 100000)
        continue()
    endif()
    if(NOT DEFINED compact_python)
        find_program(compact_python NAMES python3 NO_CACHE)
        if(NOT compact_python)
            message(FATAL_ERROR "No python3 on PATH: the trace check compacts its walk's ${compact_size}-byte module "
                "${compact_file} with tests/model/tla_compact.py. Put Python 3 on PATH.")
        endif()
    endif()
    execute_process(COMMAND "${compact_python}" "${CMAKE_CURRENT_LIST_DIR}/tla_compact.py" "${compact_file}"
        RESULT_VARIABLE compact_rc OUTPUT_VARIABLE compact_out ERROR_VARIABLE compact_out)
    message("${compact_out}")
    if(NOT compact_rc EQUAL 0)
        message(FATAL_ERROR "tla_compact.py could not read ${compact_file} (${compact_rc}): ${compact_out}")
    endif()
endforeach()
