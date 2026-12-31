execute_process(COMMAND "${TOOL}" -p . --checks=-*,stale-values "${SOURCE}"
    OUTPUT_VARIABLE result COMMAND_ERROR_IS_FATAL ANY)
foreach(name IN ITEMS "Caller::unsafe_template" "through_member" "managed_branch"
        "construct_member" "construct_default_member" "construct_cross_unit" "native_loop")
    if(NOT result MATCHES "${name} may reach a safepoint")
        message(FATAL_ERROR "Missing ${name} in:\n${result}")
    endif()
endforeach()
foreach(name IN ITEMS "safe_local" "safe_overload" "safe_branch" "Caller::safe_template"
        "Caller::unused_lambda" "dispatch" "safe_sizeof" "safe_decltype"
        "safe_noexcept" "safe_unreachable" "safe_construction" "safe_constructor_overload"
        "safe_query")
    if(result MATCHES "(^|\n)${name} may reach a safepoint")
        message(FATAL_ERROR "Unexpected ${name} in:\n${result}")
    endif()
endforeach()

execute_process(COMMAND "${TOOL}" -p . --explain=through_member "${SOURCE}"
    OUTPUT_VARIABLE witness COMMAND_ERROR_IS_FATAL ANY)
if(NOT witness MATCHES "-> Caller::unsafe_template.*-> invoke.*-> .*operator.*-> dispatch.*-> local.*-> cl::run_interpreter")
    message(FATAL_ERROR "Incomplete template witness:\n${witness}")
endif()
