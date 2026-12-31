#include "object_model/function.h"
#include <array>
#include <cstddef>

// Like CMake's CheckTypeSize, embed the target layout in an object file.
// Cross-builds can extract it without running target code on the host.
extern const auto cl_interpreter_offsets = []() consteval {
    auto record = std::to_array("CL_FUNCTION_ARGUMENT_BYTES=0x0000");
    constexpr size_t offset =
        offsetof(cl::Function, call_signature.function.argument_bytes);
    static_assert(offset <= 0xffff);
    for(size_t i = 0; i < 4; ++i)
        record[record.size() - 2 - i] =
            "0123456789abcdef"[(offset >> (4 * i)) & 15];
    return record;
}();
