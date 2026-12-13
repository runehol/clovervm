execute_process(COMMAND "${TOOL}" -p . --indirect-calls
    OUTPUT_VARIABLE result COMMAND_ERROR_IS_FATAL ANY)
foreach(fragment IN ITEMS
        "via_hooks\tfield\tHooks::field\tvoid (*)(int)"
        "via_hooks\tvirtual\tHooks::visit\tvoid ("
        "via_hooks\ttable\ttable[0]"
        "via_member_pointer\tmember-pointer\tmethod\tvoid (Hooks::*)"
        "via_pointer\tvariable\talias"
        "via_pointer\tparameter\tcallback"
        "cl::interpret\tparameter\tcallback")
    string(FIND "${result}" "${fragment}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "Missing ${fragment} in:\n${result}")
    endif()
endforeach()
# Two template instantiations share the same sites. Qualified virtual calls,
# interpreter dispatch and direct calls must not add rows.
string(REGEX MATCHALL "[^\n]+" rows "${result}")
list(LENGTH rows count)
if(NOT count EQUAL 7)
    message(FATAL_ERROR "Expected seven distinct sites:\n${result}")
endif()

execute_process(COMMAND "${TOOL}" -p . --indirect-calls "${SOURCE}"
    OUTPUT_VARIABLE filtered COMMAND_ERROR_IS_FATAL ANY)
if(filtered MATCHES "interpret" OR NOT filtered MATCHES "via_hooks")
    message(FATAL_ERROR "Incorrect translation unit filter:\n${filtered}")
endif()
