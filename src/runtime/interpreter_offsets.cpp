#include "bytecode/code_object.h"
#include "object_model/function.h"
#include <array>
#include <cstddef>

// Like CMake's CheckTypeSize, embed the target layout in an object file.
// Cross-builds can extract it without running target code on the host.
template <size_t Offset, size_t N>
static consteval auto offset_record(const char (&name)[N])
{
    static_assert(Offset <= 0xffff);
    auto record = std::to_array(name);
    for(size_t i = 0; i < 4; ++i)
        record[N - 2 - i] = "0123456789abcdef"[(Offset >> (4 * i)) & 15];
    return record;
}

extern const auto cl_argument_bytes = offset_record<offsetof(
    cl::Function, call_signature.function.argument_bytes)>(
    "CL_FUNCTION_ARGUMENT_BYTES=0x0000");
extern const auto cl_function_code =
    offset_record<offsetof(cl::Function, code_object)>(
        "CL_FUNCTION_CODE_OBJECT=0x0000");
extern const auto cl_code_argument_bytes =
    offset_record<offsetof(cl::CodeObject, function_signature.argument_bytes)>(
        "CL_CODE_ARGUMENT_BYTES=0x0000");
extern const auto cl_call_entry =
    offset_record<offsetof(cl::CodeObject, interpreter_call_entry)>(
        "CL_CODE_CALL_ENTRY=0x0000");
extern const auto cl_below_fp =
    offset_record<offsetof(cl::CodeObject, interpreter_below_fp_slots)>(
        "CL_CODE_BELOW_FP_SLOTS=0x0000");

extern const auto cl_native_function_targets =
    offset_record<offsetof(cl::CodeObject, native_function_targets)>(
        "CL_CODE_NATIVE_FUNCTION_TARGETS=0x0000");
extern const auto cl_jit_call_entry =
    offset_record<offsetof(cl::CodeObject, jit_call_entry)>(
        "CL_CODE_JIT_CALL_ENTRY=0x0000");
