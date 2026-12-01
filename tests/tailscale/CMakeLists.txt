# Tests of the Tailscale shim (src/tailscale/nts.h, docs/tailscale.md), built only with -DNEXUS_TAILSCALE=ON. Every test
# here is labelled tailscale too, so that CI's tailscale jobs run exactly these (ctest -L tailscale):
#   unit           no OS, no time, no network: tailscale_unit_lifecycle (the node's state code, src/tailscale/lifecycle,
#                  in Go: the state mapping, the start's checks, the record of the control server, the poll's settling,
#                  the state directory table), and the test program's unit groups (version, licences_unit, names,
#                  handles, start_checks, panics_unit)
#   functional     the real filesystem in a directory of the test's own, and nodes on this machine only: offline nodes
#                  (a control server on 127.0.0.1 that refuses at once), and Tailscale's in-tree test control server run
#                  inside the test program on 127.0.0.1 with its own DERP relay and STUN server
# Nothing here reaches another machine, Tailscale's hosted service or a real tailnet: that is
# `tailscale_test start_needs_login <dir>`, run by hand on a bench (docs/tailscale.md). The test program links the
# shim's test build (TESTHOOKS); nexus's build is built beside it (tailscale_checks), so CI builds both.

add_executable(tailscale_test tailscale_test.cpp)
target_compile_options(tailscale_test PRIVATE ${NEXUS_WARNINGS})
target_compile_definitions(tailscale_test PRIVATE NEXUS_TAILSCALE_NOTICES_MD="${nexus_ts_source}/NOTICES.md")
nexus_link_tailscale(tailscale_test TESTHOOKS)
if(WIN32)
    target_link_libraries(tailscale_test PRIVATE advapi32)
endif()

# What CI builds in one step: the test program, nexus's build of the shim, go vet and the licence notices' check
# (cmake/tailscale.cmake). They are independent, so a parallel build runs them side by side (CMake's Makefiles run
# separate --target goals in turn).
add_custom_target(tailscale_checks)
add_dependencies(tailscale_checks tailscale_test nexus_tailscale_shim nexus_tailscale_vet nexus_tailscale_notices_check
    nexus_tailscale_environment_check)

# The lifecycle module's Go tests, with the pinned Go (a module of its own, with no requirements).
add_test(NAME tailscale_unit_lifecycle
    COMMAND ${CMAKE_COMMAND} -E env ${nexus_go_env} CGO_ENABLED=0 ${NEXUS_GO} test -count=1 ./...
    WORKING_DIRECTORY ${nexus_ts_source}/lifecycle)
set_tests_properties(tailscale_unit_lifecycle PROPERTIES LABELS "unit;tailscale" TIMEOUT 120)

# The notices generator's Go unit tests, with the pinned Go.
add_test(NAME tailscale_unit_notices
    COMMAND ${CMAKE_COMMAND} -E env ${nexus_go_env} CGO_ENABLED=0 ${NEXUS_GO} test -count=1 ./notices
    WORKING_DIRECTORY ${nexus_ts_source})
set_tests_properties(tailscale_unit_notices PROPERTIES LABELS "unit;tailscale" TIMEOUT 60)

# The environment scanner's Go unit tests (src/tailscale/environment): every kind of read it must find.
add_test(NAME tailscale_unit_environment
    COMMAND ${CMAKE_COMMAND} -E env ${nexus_go_env} CGO_ENABLED=0 ${NEXUS_GO} test -count=1 ./environment
    WORKING_DIRECTORY ${nexus_ts_source})
set_tests_properties(tailscale_unit_environment PROPERTIES LABELS "unit;tailscale" TIMEOUT 60)

foreach(group version licences_unit names handles start_checks panics_unit)
    set(work ${CMAKE_CURRENT_BINARY_DIR}/work_${group})
    file(MAKE_DIRECTORY ${work})
    add_test(NAME tailscale_unit_${group} COMMAND tailscale_test ${group} WORKING_DIRECTORY ${work})
    set_tests_properties(tailscale_unit_${group} PROPERTIES LABELS "unit;tailscale" TIMEOUT 30)
endforeach()

# The groups, here and in .github/workflows/tailscale.yml's list for macOS's x86_64 slice.
set(NEXUS_TAILSCALE_FUNCTIONAL licences state_dir refusals refuses_inherited_key lock lock_two_process panics log_cap
    quiet unreachable certificate watch threads sign_in tailnet restart expiry control_down auth_key long_sign_in
    control_error control_blackhole close_each_other)
foreach(group ${NEXUS_TAILSCALE_FUNCTIONAL})
    set(work ${CMAKE_CURRENT_BINARY_DIR}/work_${group})
    file(MAKE_DIRECTORY ${work})
    add_test(NAME tailscale_functional_${group} COMMAND tailscale_test ${group} WORKING_DIRECTORY ${work})
    set_tests_properties(tailscale_functional_${group} PROPERTIES LABELS "functional;tailscale" TIMEOUT 120)
endforeach()
# A fake key, in the environment from the process's start.
set_tests_properties(tailscale_functional_refuses_inherited_key PROPERTIES
    ENVIRONMENT "TS_AUTHKEY=a-value-that-must-not-be-shown")

# Two runtimes in one program: the Starlark engine (a Rust static library, nexus_policy) and the shim (a Go c-archive)
# linked side by side, in both orders, as the one program will link them. Each program links, which no duplicate
# symbol stops, and runs both: the shim's version (the Go runtime, started by the archive's constructor) and a preview
# through the engine's C ABI (src/policy/cli.h). No network, no time; nexus's build of the shim, not the test hooks'.
if(TARGET nexus_policy AND NOT WIN32)
    foreach(order IN ITEMS rust_first go_first)
        add_executable(policy_beside_go_${order} policy_beside_go.cpp)
        target_compile_options(policy_beside_go_${order} PRIVATE ${NEXUS_WARNINGS})
        if(order STREQUAL "rust_first")
            target_link_libraries(policy_beside_go_${order} PRIVATE nexus_policy)
            nexus_link_tailscale(policy_beside_go_${order})
        else()
            nexus_link_tailscale(policy_beside_go_${order})
            target_link_libraries(policy_beside_go_${order} PRIVATE nexus_policy)
        endif()
        add_test(NAME tailscale_unit_policy_beside_go_${order} COMMAND policy_beside_go_${order}
            "${PROJECT_SOURCE_DIR}/policy/rules")
        set_tests_properties(tailscale_unit_policy_beside_go_${order} PROPERTIES LABELS "unit;tailscale" TIMEOUT 30)
    endforeach()
    add_dependencies(tailscale_checks policy_beside_go_rust_first policy_beside_go_go_first)
endif()
