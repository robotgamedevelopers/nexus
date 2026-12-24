# build_unit_deploy_ready: a build made on another Mac (tools/nexus-deploy-main MAKE_READY, READY; docs/builds.md) is
# taken only whole and only of the commit deployed, and says which tests passed on it. PLANT=skip-list: a check that
# does not read the files must fail this. Pure: files in WORK only, no network, no signature, no time.
cmake_minimum_required(VERSION 3.28)
if(NOT ROOT OR NOT WORK)
    message(FATAL_ERROR "deploy_ready:FAIL give -DROOT=<repository> and -DWORK=<folder for this test>")
endif()
find_program(BASH bash)
find_program(SHASUM shasum)
if(NOT BASH OR NOT SHASUM)
    message(FATAL_ERROR "deploy_ready:FAIL this check needs bash and shasum")
endif()
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
file(READ "${ROOT}/tools/nexus-deploy-main" text)
string(REGEX MATCH "# BEGIN ready_build[^\n]*\n.*\n# END ready_build[^\n]*\n" block "${text}")
if(block STREQUAL "")
    message(FATAL_ERROR "deploy_ready:FAIL tools/nexus-deploy-main has no ready_build block")
endif()
if(PLANT STREQUAL "skip-list")
    string(REPLACE "cmp -s - \"$1/ready.list\"" "cat > /dev/null" block "${block}")
endif()
file(WRITE "${WORK}/block.sh" "${block}")
file(WRITE "${WORK}/run.sh" [=[
set -euo pipefail
source ./block.sh
fail() { echo "deploy_ready:FAIL $1"; exit 1; }
make() {
  rm -rf ready; mkdir -p ready/bin "ready/Nexus.app/a dir"
  echo program > ready/bin/one; echo other > "ready/Nexus.app/a dir/two"; ln -s "a dir/two" ready/Nexus.app/link
  ready_seal ready c0ffee "ctest -L unit (100% tests passed)"
}
refused() { if out=$(ready_check ready "$2"); then fail "$1: taken"; fi; case "$out" in "deploy: "*"$3"*) ;; *) fail "$1: said '$out'";; esac; }
make; ready_check ready c0ffee || fail "a whole build is refused"
cp -R ready copy && ready_check copy c0ffee || fail "its copy is refused"
[ "$(ready_word ready tests)" = "ctest -L unit (100% tests passed)" ] || fail "the tests are not said"
refused "another commit" beef "not from beef"
make; echo changed > ready/bin/one; refused "a file changed" c0ffee "copy it again"
make; rm "ready/Nexus.app/a dir/two"; refused "a file missing" c0ffee "copy it again"
make; echo more > ready/bin/more; refused "a file more" c0ffee "copy it again"
make; ln -sf elsewhere ready/Nexus.app/link; refused "a link changed" c0ffee "copy it again"
make; rm ready/ready.list; refused "no list" c0ffee "no ready build"
make; ready_seal ready c0ffee ""; refused "no tests" c0ffee "which tests"
echo "deploy_ready: as expected"
]=])
execute_process(COMMAND ${BASH} run.sh WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE out)
message(STATUS "${out}")
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "deploy_ready:FAIL")
endif()
