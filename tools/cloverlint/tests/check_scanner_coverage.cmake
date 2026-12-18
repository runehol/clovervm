execute_process(COMMAND "${TOOL}" -p scanner_coverage --scanner-coverage
    ERROR_VARIABLE diagnostics OUTPUT_VARIABLE summary COMMAND_ERROR_IS_FATAL ANY)
if(NOT summary MATCHES "Checked 4 of 7 registered native layouts")
    message(FATAL_ERROR "Unexpected scanner coverage summary\n${summary}\n${diagnostics}")
endif()
string(REGEX MATCHALL "warning: strong field" warnings "${diagnostics}")
list(LENGTH warnings count)
if(NOT count EQUAL 3
   OR NOT diagnostics MATCHES "cl::Short::missing at byte 8 .* cl::Short"
   OR NOT diagnostics MATCHES "cl::Base::inherited at byte 8 .* cl::Late"
   OR NOT diagnostics MATCHES "cl::Empty::missing at byte 0 .* cl::Empty"
   OR NOT diagnostics MATCHES "registered GC span is \\[0, 8\\) bytes")
    message(FATAL_ERROR "Unexpected scanner coverage diagnostics\n${diagnostics}")
endif()

if(diagnostics MATCHES "missing write barrier|potentially stale")
    message(FATAL_ERROR "Scanner-only run included flow diagnostics\n${diagnostics}")
endif()

execute_process(COMMAND "${TOOL}" -p scanner_coverage --scanner-coverage
    --stale-values --write-barriers "${SOURCE}"
    ERROR_VARIABLE combined OUTPUT_VARIABLE listing COMMAND_ERROR_IS_FATAL ANY)
if(NOT listing MATCHES "Checked 4 of 7 registered native layouts"
   OR NOT combined MATCHES "warning: strong field cl::Short::missing"
   OR NOT combined MATCHES "warning: missing write barrier"
   OR NOT combined MATCHES "warning: potentially stale")
    message(FATAL_ERROR "Combined run missed diagnostics\n${listing}\n${combined}")
endif()
