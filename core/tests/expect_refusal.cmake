# Runs COMMAND (its arguments separated by |) and passes only when it fails and its output holds EXPECT: a check
# that must refuse what was planted.
cmake_minimum_required(VERSION 3.20)
string(REPLACE "|" ";" command "${COMMAND}")
execute_process(COMMAND ${command} RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE out)
message("${out}")
if(result EQUAL 0)
    message(FATAL_ERROR "expect_refusal: the command passed; it must refuse (${EXPECT})")
endif()
string(FIND "${out}" "${EXPECT}" at)
if(at EQUAL -1)
    message(FATAL_ERROR "expect_refusal: the command failed, but not with '${EXPECT}'")
endif()
message("expect_refusal: refused, as planted: ${EXPECT}")
