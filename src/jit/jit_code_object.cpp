#include "jit/jit_code_object.h"

#include "runtime/fatal.h"

#include <cassert>
#include <cstdint>
#include <utility>

namespace cl::jit
{
    JitCodeObject::JitCodeObject(CodeSlice code_slice,
                                 MachineAddress interpreter_tail_entry_thunk,
                                 std::span<std::byte> constant_pool,
                                 size_t tagged_value_count,
                                 size_t encoded_code_size,
                                 FrameLayout frame_layout,
                                 ReferenceMapTable reference_maps)
        : HeapObject(native_layout), code_slice_(code_slice),
          interpreter_tail_entry_thunk_(interpreter_tail_entry_thunk),
          constant_pool_(constant_pool),
          tagged_value_count_(tagged_value_count),
          encoded_code_size_(encoded_code_size), frame_layout_(frame_layout),
          reference_maps_(std::move(reference_maps))
    {
#if defined(__aarch64__)
        if(interpreter_tail_entry_thunk.bits_for_indirect_target() == 0)
        {
            fatal("JIT code object requires an interpreter entry thunk");
        }
#endif
        assert(encoded_code_size != 0);
        assert(encoded_code_size <= code_slice.capacity());
        assert(tagged_value_count <= constant_pool.size() / sizeof(Value));
        assert(reinterpret_cast<uintptr_t>(constant_pool.data()) %
                   alignof(Value) ==
               0);
        // GC-invariant: Minor GC requires the allocator to remember this
        // stable object because its tagged pool can contain young values.
    }

    void JitCodeObject::destroy(VirtualMachine *, HeapObject *obj)
    {
        assert(obj->native_layout_id() == native_layout);
        JitCodeObject *jit_code = static_cast<JitCodeObject *>(obj);
        jit_code->~JitCodeObject();
    }

}  // namespace cl::jit
