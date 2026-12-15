# build_unit_deploy_policy_runtime: the server deploy (tools/nexus-deploy-main) gives the policy runtime every module of
# the policy package, and a runtime that cannot import them is put back as it was. 2026-12-15, v1.0.72: the deploy copied
# three named modules, policy/pyproject.toml had a fourth (wall_floor, new in the release), and every driver started after
# it failed at `import nexus_policy` (Stella's three times, then held). Checked by running the script's own
# update_policy_runtime block (cut out between its BEGIN and END lines, never a copy of it) on a clean venv made here, with
# this repository's own policy modules:
#   1. a clean venv: every module policy/pyproject.toml names is placed, and each imports in a fresh interpreter of that
#      venv started outside the checkout (so only the installed copy can answer); every module in policy/ (but the tests
#      and the generator) is one of them; the runtime's nexus_rpc is this checkout's;
#   2. a module that does not import: a named `deploy:` line and a failing return, the old modules back byte for byte and
#      a module new in that commit removed again;
#   3. a module in policy/ that policy/pyproject.toml leaves out: a named `deploy:` line, a failing return, and nothing
#      in the runtime changed;
#   4. the script calls the block, and the old hand-kept list of modules is gone.
#   cmake -DROOT=<repository> -DWORK=<empty folder> [-DPLANT=hardcoded] -P deploy_policy_runtime_check.cmake
# PLANT=hardcoded makes the block copy the three modules v1.0.72 named, and the check must go red
# (build_unit_deploy_policy_runtime_detects_hardcoded).
# The venv has no pip and no network: starlark, the package's one declared dependency, is a stand-in module placed in it,
# so a module that is missing is always one of the package's own.
cmake_minimum_required(VERSION 3.28)
if(NOT ROOT OR NOT WORK)
    message(FATAL_ERROR "deploy_runtime:FAIL give -DROOT=<repository> and -DWORK=<folder for this test>")
endif()
find_program(BASH bash)
find_program(PYTHON3 NAMES python3.13 python3.12 python3.11 python3)
if(NOT BASH OR NOT PYTHON3)
    message(FATAL_ERROR "deploy_runtime:FAIL this check needs bash and python3 (3.11 or later)")
endif()
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")

set(script "${ROOT}/tools/nexus-deploy-main")
file(READ "${script}" text)
set(failures 0)
function(expect what)
    if(NOT (${ARGN}))
        message(STATUS "deploy_runtime: not as expected: ${what}")
        math(EXPR n "${failures} + 1")
        set(failures ${n} PARENT_SCOPE)
    endif()
endfunction()

string(REGEX MATCH "# BEGIN update_policy_runtime[^\n]*\n.*\n# END update_policy_runtime[^\n]*\n" block "${text}")
string(LENGTH "${block}" block_length)
expect("tools/nexus-deploy-main has an update_policy_runtime block" block_length GREATER 0)
if(PLANT STREQUAL "hardcoded")
    string(REGEX REPLACE "\n  mods=\\$\\([^\n]*\n[^\n]*\n" "\n  mods=\"nexus_policy ai_identity nova_steer\"\n" block "${block}")
endif()
file(WRITE "${WORK}/block.sh" "${block}")
file(WRITE "${WORK}/run.sh" [=[#!/bin/bash
set -euo pipefail
source "$WORK/block.sh"
cd "$REPO"
update_policy_runtime "$RUNTIME" "$WORK/bak"
]=])

# The checkout: this repository's policy package and a small nexus_rpc of its own.
set(repo "${WORK}/repo")
file(GLOB policy_sources "${ROOT}/policy/*.py")
file(COPY ${policy_sources} "${ROOT}/policy/pyproject.toml" DESTINATION "${repo}/policy")
file(WRITE "${repo}/drivers/rpc/nexus_rpc/__init__.py" "CHECKOUT = 'new'\n")

# The runtime: a clean venv, no pip, with the stand-in starlark, and an old nexus_rpc.
set(runtime "${WORK}/runtime")
execute_process(COMMAND "${PYTHON3}" -m venv --without-pip "${runtime}" RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "deploy_runtime:FAIL python3 -m venv: ${err}")
endif()
execute_process(COMMAND "${runtime}/bin/python" -I -c "import sys, sysconfig; assert sys.version_info >= (3, 11); print(sysconfig.get_paths()['purelib'])"
    RESULT_VARIABLE rc OUTPUT_VARIABLE sp ERROR_VARIABLE err OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "deploy_runtime:FAIL the venv's python is not 3.11 or later: ${err}")
endif()
file(WRITE "${sp}/starlark.py" "\"\"\"A stand-in for the starlark package (this test has no network); nothing calls it at import.\"\"\"\n")
file(WRITE "${sp}/nexus_rpc/__init__.py" "CHECKOUT = 'the copy that served before'\n")

function(deploy out_rc out_text)
    execute_process(COMMAND ${CMAKE_COMMAND} -E env "WORK=${WORK}" "REPO=${repo}" "RUNTIME=${runtime}" "${BASH}" "${WORK}/run.sh"
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    set(${out_rc} ${rc} PARENT_SCOPE)
    set(${out_text} "${out}${err}" PARENT_SCOPE)
endfunction()
# every module the package names, as policy/pyproject.toml lists them
execute_process(COMMAND "${runtime}/bin/python" -I -c "import sys, tomllib; print(';'.join(tomllib.load(open(sys.argv[1], 'rb'))['tool']['setuptools']['py-modules']))"
    "${repo}/policy/pyproject.toml" OUTPUT_VARIABLE modules OUTPUT_STRIP_TRAILING_WHITESPACE)
list(LENGTH modules module_count)
expect("policy/pyproject.toml names the package's modules" module_count GREATER 0)

# 1. a clean venv: every module placed and importable from the installed copy alone.
deploy(rc out)
expect("a clean venv takes the policy package (exit ${rc}): ${out}" rc EQUAL 0)
foreach(m IN LISTS modules)
    expect("${m}.py is placed in the runtime" EXISTS "${sp}/${m}.py")
endforeach()
string(REPLACE ";" " " module_words "${modules}")
execute_process(COMMAND "${runtime}/bin/python" -I -c
    "import importlib, os, sys; [print(m, os.path.dirname(importlib.import_module(m).__file__)) for m in sys.argv[2:] if os.path.dirname(importlib.import_module(m).__file__) != sys.argv[1]]"
    "${sp}" ${modules} WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE rc OUTPUT_VARIABLE strays ERROR_VARIABLE err)
expect("every module of the installed package imports in a fresh interpreter (exit ${rc}): ${err}" rc EQUAL 0)
expect("every module comes from the runtime's own site-packages: ${strays}" NOT strays)
file(GLOB sources RELATIVE "${repo}/policy" "${repo}/policy/*.py")
foreach(source IN LISTS sources)
    string(REGEX REPLACE "\\.py$" "" m "${source}")
    if(NOT m MATCHES "^test_" AND NOT m MATCHES "_gen$")
        list(FIND modules "${m}" at)
        expect("policy/${source} is one of policy/pyproject.toml's py-modules" at GREATER -1)
    endif()
endforeach()
file(READ "${sp}/nexus_rpc/__init__.py" rpc)
expect("the runtime's nexus_rpc is this checkout's" rpc STREQUAL "CHECKOUT = 'new'\n")

# 2. a module that does not import: the old ones back, the new one gone.
set(placed_policy "")
if(EXISTS "${sp}/nexus_policy.py")
    file(READ "${sp}/nexus_policy.py" placed_policy)
endif()
file(WRITE "${sp}/nexus_policy.py" "${placed_policy}\n# the copy that served before\n")
file(READ "${sp}/nexus_policy.py" old_policy)
file(READ "${repo}/policy/pyproject.toml" pyproject)
string(REPLACE "py-modules = [" "py-modules = [\"planted_new\", " planted_pyproject "${pyproject}")
file(WRITE "${repo}/policy/pyproject.toml" "${planted_pyproject}")
file(WRITE "${repo}/policy/planted_new.py" "raise ImportError('planted: this module does not import')\n")
deploy(rc out)
expect("a module that does not import fails the step" NOT rc EQUAL 0)
expect("it says so on a deploy: line: ${out}" out MATCHES "deploy: [^\n]*cannot import this commit's policy")
file(READ "${sp}/nexus_policy.py" back)
expect("the old nexus_policy.py is back" back STREQUAL old_policy)
expect("the module new in that commit is removed again" NOT EXISTS "${sp}/planted_new.py")
file(WRITE "${repo}/policy/pyproject.toml" "${pyproject}")
file(REMOVE "${repo}/policy/planted_new.py")

# 3. a module the pyproject leaves out: nothing changed.
file(WRITE "${repo}/policy/left_out.py" "VALUE = 1\n")
deploy(rc out)
expect("a module left out of py-modules fails the step" NOT rc EQUAL 0)
expect("it names the module on a deploy: line: ${out}" out MATCHES "deploy: [^\n]*leaves out left_out")
file(READ "${sp}/nexus_policy.py" back)
expect("the runtime is left as it was" back STREQUAL old_policy)
file(REMOVE "${repo}/policy/left_out.py")

# 4. the script calls the block; the hand-kept list is gone.
string(FIND "${text}" "\nupdate_policy_runtime \"$DIR/policy-runtime\"" call_at)
expect("tools/nexus-deploy-main calls update_policy_runtime on the runtime" call_at GREATER -1)
string(FIND "${text}" "cp -p policy/nexus_policy.py policy/ai_identity.py" old_at)
expect("the old hand-kept list of policy modules is gone" old_at EQUAL -1)

if(failures GREATER 0)
    message(FATAL_ERROR "deploy_runtime:FAIL ${failures} not as expected")
endif()
message(STATUS "deploy_runtime: ok")
