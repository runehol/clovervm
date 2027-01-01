file(STRINGS "${OBJECT}" records REGEX "CL_[A-Z_]+=0x[0-9a-f]+")
set(header "")
foreach(field IN ITEMS CL_FUNCTION_ARGUMENT_BYTES CL_FUNCTION_CODE_OBJECT
                       CL_CODE_ARGUMENT_BYTES CL_CODE_CALL_ENTRY CL_CODE_BELOW_FP_SLOTS
                       CL_CODE_JIT_CALL_ENTRY CL_CODE_NATIVE_FUNCTION_TARGETS)
    if(NOT records MATCHES "${field}=(0x[0-9a-f]+)")
        message(FATAL_ERROR "Missing ${field} in ${OBJECT}")
    endif()
    string(APPEND header "#define ${field} ${CMAKE_MATCH_1}\n")
endforeach()
file(WRITE "${OUTPUT}" "${header}")
