#include "jit/jit_code_object.h"

#include "object_model/refcount.h"
#include "runtime/fatal.h"

#include <cassert>

namespace cl::jit
{
    JitCodeObject::JitCodeObject(CodeSlice code,
                                 MachineAddress interpreter_tail_entry_thunk,
                                 std::span<std::byte> constant_pool,
                                 size_t tagged_value_count,
                                 size_t encoded_code_size,
                                 uint32_t managed_frame_spill_extent)
        : HeapObject(native_layout), code_(code),
          interpreter_tail_entry_thunk_(interpreter_tail_entry_thunk),
          constant_pool_(constant_pool),
          tagged_value_count_(tagged_value_count),
          encoded_code_size_(encoded_code_size),
          managed_frame_spill_extent_(managed_frame_spill_extent)
    {
#if defined(__aarch64__)
        if(interpreter_tail_entry_thunk.bits_for_indirect_target() == 0)
        {
            fatal("JIT code object requires an interpreter entry thunk");
        }
#endif
        assert(encoded_code_size != 0);
        assert(encoded_code_size <= code.capacity());
        assert(tagged_value_count <= constant_pool.size() / sizeof(Value));
        assert(reinterpret_cast<uintptr_t>(constant_pool.data()) %
                   alignof(Value) ==
               0);
        for(Value value: tagged_values())
        {
            incref(value);
        }
    }

    void JitCodeObject::trace_strong_references(HeapObject *obj,
                                                StrongSlotVisitor visitor)
    {
        assert(obj->native_layout_id() == native_layout);
        JitCodeObject *jit_code = static_cast<JitCodeObject *>(obj);
        for(Value &value: jit_code->tagged_values())
        {
            visitor(HeapReferenceSlot(&value));
        }
    }

    void JitCodeObject::release_managed_references(HeapObject *obj)
    {
        assert(obj->native_layout_id() == native_layout);
        JitCodeObject *jit_code = static_cast<JitCodeObject *>(obj);
        for(Value &value: jit_code->tagged_values())
        {
            decref(value);
            value = Value::not_present();
        }
    }

    void JitCodeObject::destroy(HeapObject *obj)
    {
        assert(obj->native_layout_id() == native_layout);
        JitCodeObject *jit_code = static_cast<JitCodeObject *>(obj);
        jit_code->~JitCodeObject();
    }

}  // namespace cl::jit
