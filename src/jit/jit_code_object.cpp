#include "jit/jit_code_object.h"

#include "jit/code_cache_slab.h"
#include "runtime/fatal.h"
#include "runtime/virtual_machine.h"

#include <cassert>
#include <cstdint>
#include <utility>

namespace cl::jit
{
    namespace
    {
        CodeCacheSlab &slab_for(VirtualMachine *vm, MachineAddress entry)
        {
            CodeCacheSlab *slab = vm->lookup_code_cache_slab(entry);
            if(!slab)
                fatal("JIT code object requires a registered code cache slab");
            return *slab;
        }
    }  // namespace

    JitCodeObject::JitCodeObject(VirtualMachine *vm, const CodeObject *source,
                                 CodeSlice code_slice,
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
          reference_maps_(std::move(reference_maps)), source_(source)
    {
#if defined(__aarch64__)
        if(interpreter_tail_entry_thunk.bits() == 0)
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
        slab_for(vm, entry()).register_jit_code_object(*this);
        vm->publish_reference_maps(reference_maps_, this);
        // GC-invariant: Minor GC requires the allocator to remember this
        // stable object because its tagged pool can contain young values.
    }

    void JitCodeObject::destroy(VirtualMachine *vm, HeapObject *obj)
    {
        assert(obj->native_layout_id() == native_layout);
        JitCodeObject *jit_code = static_cast<JitCodeObject *>(obj);
        slab_for(vm, jit_code->entry()).unregister_jit_code_object(*jit_code);
        vm->unpublish_reference_maps(jit_code->reference_maps(), jit_code);
        jit_code->~JitCodeObject();
    }

}  // namespace cl::jit
