# Negative-control and positive verification for app/window/cmake/gen_bindings_fallback.cmake.
if(NOT DEFINED GEN_SCRIPT)
    set(GEN_SCRIPT "${CMAKE_CURRENT_LIST_DIR}/../cmake/gen_bindings_fallback.cmake")
endif()

if(DEFINED ENV{TMPDIR} AND NOT "$ENV{TMPDIR}" STREQUAL "")
    set(_scratch "$ENV{TMPDIR}/nexus-gen-bindings-fallback-test")
elseif(DEFINED ENV{TEMP} AND NOT "$ENV{TEMP}" STREQUAL "")
    set(_scratch "$ENV{TEMP}/nexus-gen-bindings-fallback-test")
else()
    set(_scratch "/tmp/nexus-gen-bindings-fallback-test")
endif()

file(REMOVE_RECURSE "${_scratch}")
file(MAKE_DIRECTORY "${_scratch}")

function(_run_gen star_path out_hdr out_rc out_msg)
    execute_process(
        COMMAND "${CMAKE_COMMAND}"
            "-DBINDINGS_STAR=${star_path}"
            "-DOUT_HEADER=${out_hdr}"
            -P "${GEN_SCRIPT}"
        RESULT_VARIABLE _rc
        OUTPUT_VARIABLE _out
        ERROR_VARIABLE _err
    )
    set(${out_rc} "${_rc}" PARENT_SCOPE)
    set(${out_msg} "${_out}\n${_err}" PARENT_SCOPE)
endfunction()

function(_expect_fail case_name star_path expected_substr)
    set(_hdr "${_scratch}/${case_name}.h")
    _run_gen("${star_path}" "${_hdr}" _rc _msg)
    if(_rc EQUAL 0)
        file(REMOVE_RECURSE "${_scratch}")
        message(FATAL_ERROR "FAIL (${case_name}): expected non-zero exit, got 0")
    endif()
    if(EXISTS "${_hdr}")
        file(REMOVE_RECURSE "${_scratch}")
        message(FATAL_ERROR "FAIL (${case_name}): header should not be written on failure")
    endif()
    string(FIND "${_msg}" "${expected_substr}" _pos)
    if(_pos EQUAL -1)
        file(REMOVE_RECURSE "${_scratch}")
        message(FATAL_ERROR "FAIL (${case_name}): error missing '${expected_substr}'\n${_msg}")
    endif()
    message(STATUS "PASS (${case_name}): refused as expected")
endfunction()

# 1. Real game/views/bindings.star (when present) must succeed cleanly.
if(DEFINED BINDINGS_STAR AND EXISTS "${BINDINGS_STAR}")
    set(_real_hdr "${_scratch}/real.h")
    _run_gen("${BINDINGS_STAR}" "${_real_hdr}" _rc_real _msg_real)
    if(NOT _rc_real EQUAL 0)
        file(REMOVE_RECURSE "${_scratch}")
        message(FATAL_ERROR "FAIL (real bindings.star): rc=${_rc_real}\n${_msg_real}")
    endif()
    file(READ "${_real_hdr}" _real_txt)
    string(FIND "${_real_txt}" "kGeneratedBindingsFallbackJson" _kpos)
    if(_kpos EQUAL -1)
        file(REMOVE_RECURSE "${_scratch}")
        message(FATAL_ERROR "FAIL (real bindings.star): missing kGeneratedBindingsFallbackJson")
    endif()
    message(STATUS "PASS (real bindings.star)")
endif()

# 2. Valid minimal synthetic fixture must pass.
set(_valid_star "${_scratch}/valid.star")
set(_valid_hdr "${_scratch}/valid.h")
file(WRITE "${_valid_star}"
    "DEFAULT_BINDING_GROUPS = {\n"
    "    \"window_keys\": [\n"
    "        {\"key\": \"Command+K\", \"action\": \"quick_switcher\", \"desc\": \"Quick\", \"listed\": True},\n"
    "        {\"key\": \"Command+Escape\", \"action\": \"stop\", \"desc\": \"Stop\", \"listed\": True, \"locked\": True},\n"
    "    ],\n"
    "    \"ui_keys\": [\n"
    "        {\"key\": \"Escape\", \"action\": \"dismiss\", \"desc\": \"Dismiss\", \"listed\": True, \"locked\": True},\n"
    "    ],\n"
    "}\n")
_run_gen("${_valid_star}" "${_valid_hdr}" _rc_ok _msg_ok)
if(NOT _rc_ok EQUAL 0)
    file(REMOVE_RECURSE "${_scratch}")
    message(FATAL_ERROR "FAIL (valid synthetic): rc=${_rc_ok}\n${_msg_ok}")
endif()
message(STATUS "PASS (valid synthetic)")

# 3. Negative controls: every malformed / unrecognized / unclosed / single-quoted / out-of-order case must fail!
file(WRITE "${_scratch}/c1.star"
    "DEFAULT_BINDING_GROUPS = {\n"
    "    \"window_keys\": [\n"
    "        unexpected_bare_identifier\n"
    "        {\"key\": \"Command+K\", \"action\": \"quick_switcher\", \"desc\": \"Quick\", \"listed\": True},\n"
    "    ],\n"
    "    \"ui_keys\": [\n"
    "        {\"key\": \"Escape\", \"action\": \"dismiss\", \"desc\": \"Dismiss\", \"listed\": True, \"locked\": True},\n"
    "    ],\n"
    "}\n")
_expect_fail("unrecognized-line-in-section" "${_scratch}/c1.star" "malformed, single-quoted")

file(WRITE "${_scratch}/c2.star"
    "DEFAULT_BINDING_GROUPS = {\n"
    "    'window_keys': [\n"
    "    \"window_keys\": [\n"
    "        {\"key\": \"Command+K\", \"action\": \"quick_switcher\", \"desc\": \"Quick\", \"listed\": True},\n"
    "    ],\n"
    "    \"ui_keys\": [\n"
    "        {\"key\": \"Escape\", \"action\": \"dismiss\", \"desc\": \"Dismiss\", \"listed\": True, \"locked\": True},\n"
    "    ],\n"
    "}\n")
_expect_fail("unrecognized-line-in-groups" "${_scratch}/c2.star" "unrecognized line in DEFAULT_BINDING_GROUPS")

file(WRITE "${_scratch}/c3.star"
    "DEFAULT_BINDING_GROUPS = {\n"
    "    \"window_keys\": [\n"
    "        {\"key\": \"Command+K\", \"action\": \"quick_switcher\", \"desc\": \"Quick\", \"listed\": True},\n"
    "    \"ui_keys\": [\n"
    "        {\"key\": \"Escape\", \"action\": \"dismiss\", \"desc\": \"Dismiss\", \"listed\": True, \"locked\": True},\n"
    "    ],\n"
    "}\n")
_expect_fail("unclosed-section-before-next" "${_scratch}/c3.star" "malformed, single-quoted")

file(WRITE "${_scratch}/c4.star"
    "DEFAULT_BINDING_GROUPS = {\n"
    "    \"window_keys\": [\n"
    "        {\"key\": \"Command+K\", \"action\": \"quick_switcher\", \"desc\": \"Quick\", \"listed\": True},\n"
    "    ],\n"
    "    \"ui_keys\": [\n"
    "        {\"key\": \"Escape\", \"action\": \"dismiss\", \"desc\": \"Dismiss\", \"listed\": True, \"locked\": True},\n")
_expect_fail("unclosed-section-eof" "${_scratch}/c4.star" "unclosed section 'ui_keys' at EOF")

file(WRITE "${_scratch}/c5.star"
    "DEFAULT_BINDING_GROUPS = {\n"
    "    \"window_keys\": [\n"
    "        {'key': 'Command+K', 'action': 'quick_switcher', 'desc': 'Quick', 'listed': True},\n"
    "    ],\n"
    "    \"ui_keys\": [\n"
    "        {\"key\": \"Escape\", \"action\": \"dismiss\", \"desc\": \"Dismiss\", \"listed\": True, \"locked\": True},\n"
    "    ],\n"
    "}\n")
_expect_fail("single-quoted-entry" "${_scratch}/c5.star" "malformed, single-quoted")

file(WRITE "${_scratch}/c6.star"
    "DEFAULT_BINDING_GROUPS = {\n"
    "    \"window_keys\": [\n"
    "        {\"key\": \"Command+K\", \"desc\": \"Quick\", \"listed\": True},\n"
    "    ],\n"
    "    \"ui_keys\": [\n"
    "        {\"key\": \"Escape\", \"action\": \"dismiss\", \"desc\": \"Dismiss\", \"listed\": True, \"locked\": True},\n"
    "    ],\n"
    "}\n")
_expect_fail("malformed-entry-missing-action" "${_scratch}/c6.star" "malformed, single-quoted")

file(WRITE "${_scratch}/c7.star"
    "DEFAULT_BINDING_GROUPS = {\n"
    "    \"window_keys\": [\n"
    "        {\"action\": \"quick_switcher\", \"key\": \"Command+K\", \"desc\": \"Quick\", \"listed\": True},\n"
    "    ],\n"
    "    \"ui_keys\": [\n"
    "        {\"key\": \"Escape\", \"action\": \"dismiss\", \"desc\": \"Dismiss\", \"listed\": True, \"locked\": True},\n"
    "    ],\n"
    "}\n")
_expect_fail("key-order-mismatch" "${_scratch}/c7.star" "malformed, single-quoted")

file(WRITE "${_scratch}/c8.star"
    "DEFAULT_BINDING_GROUPS = {\n"
    "    \"window_keys\": [\n"
    "        {\"key\": \"Command+K\", \"action\": \"quick_switcher\", \"desc\": \"Quick\", \"listed\": True},\n"
    "        {\"key\": \"Command+K\", \"action\": \"find\", \"desc\": \"Find\", \"listed\": True},\n"
    "    ],\n"
    "    \"ui_keys\": [\n"
    "        {\"key\": \"Escape\", \"action\": \"dismiss\", \"desc\": \"Dismiss\", \"listed\": True, \"locked\": True},\n"
    "    ],\n"
    "}\n")
_expect_fail("duplicate-key" "${_scratch}/c8.star" "duplicate window_keys key")

file(REMOVE_RECURSE "${_scratch}")
message(STATUS "gen_bindings_fallback_test: all positive and negative-control checks passed")
