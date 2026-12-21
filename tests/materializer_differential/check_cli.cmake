file(MAKE_DIRECTORY "${TEST_DIR}")
set(input "${FIXTURE_DIR}/example.json")
execute_process(COMMAND "${RUNNER}" "${input}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 15)
if(NOT "${result}" STREQUAL "0" OR NOT "${error}" STREQUAL "")
    message(FATAL_ERROR "Materializer failed (${result}): ${error}")
endif()
file(READ "${FIXTURE_DIR}/example.expected.json" expected)
string(JSON equal EQUAL "${output}" "${expected}")
if(NOT equal)
    message(FATAL_ERROR "Unexpected materializer result: ${output}")
endif()

function(expect_failure)
    execute_process(COMMAND "${RUNNER}" ${ARGN}
        RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 15)
    if(NOT "${result}" STREQUAL "1" OR NOT "${output}" STREQUAL "" OR
       NOT "${error}" MATCHES "^materializer_cpp: .+")
        message(FATAL_ERROR "Expected clean failure for ${ARGN}, got ${result}: ${output} ${error}")
    endif()
endfunction()

expect_failure()
expect_failure("${input}" "${input}")
expect_failure("${TEST_DIR}/missing.json")
file(WRITE "${TEST_DIR}/invalid.json" "{")
expect_failure("${TEST_DIR}/invalid.json")
file(WRITE "${TEST_DIR}/invalid.json" "{}")
expect_failure("${TEST_DIR}/invalid.json")
