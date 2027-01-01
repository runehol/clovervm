#ifndef CL_JIT_CODE_OBJECT_H
#define CL_JIT_CODE_OBJECT_H

#include "jit/code_cache_types.h"
#include "jit/frame_layout.h"
#include "memory/native_layout_declarations.h"
#include "object_model/heap_object.h"
#include "object_model/heap_ptr.h"
#include "object_model/value.h"
#include "runtime/reference_map_table.h"

#include <cstddef>
#include <span>

namespace cl
{
    class CodeObject;
    class VirtualMachine;
}  // namespace cl

namespace cl::jit
{
    class JitCodeObject : public HeapObject
    {
    public:
        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::JitCodeObject;
        static constexpr Mobility mobility = Mobility::Stable;

        JitCodeObject(VirtualMachine *vm, const CodeObject *source,
                      CodeSlice code_slice,
                      MachineAddress interpreter_tail_entry_thunk,
                      std::span<std::byte> constant_pool,
                      size_t tagged_value_count, size_t encoded_code_size,
                      FrameLayout frame_layout,
                      ReferenceMapTable reference_maps);

        const CodeSlice &code() const { return code_slice_; }
        static constexpr size_t entry_offset()
        {
            return offsetof(JitCodeObject, code_slice_) +
                   CodeSlice::execute_address_offset();
        }
        MachineAddress entry() const { return code_slice_.execute_address(); }
        MachineAddress interpreter_tail_entry_thunk() const
        {
            return interpreter_tail_entry_thunk_;
        }
        size_t encoded_code_size() const { return encoded_code_size_; }
        const FrameLayout &frame_layout() const { return frame_layout_; }
        const ReferenceMapTable &reference_maps() const
        {
            return reference_maps_;
        }

        std::span<std::byte> constant_pool() { return constant_pool_; }
        std::span<const std::byte> constant_pool() const
        {
            return constant_pool_;
        }
        std::span<Value> tagged_values()
        {
            return {reinterpret_cast<Value *>(constant_pool_.data()),
                    tagged_value_count_};
        }
        std::span<const Value> tagged_values() const
        {
            return {reinterpret_cast<const Value *>(constant_pool_.data()),
                    tagged_value_count_};
        }

        static void destroy(VirtualMachine *vm, HeapObject *obj);
        template <typename Visitor>
        void visit_custom_strong_slots(Visitor &&visitor)
        {
            if(source_)
                visitor(HeapReferenceSlot(&source_));
            for(Value &value: tagged_values())
            {
                visitor(HeapReferenceSlot(&value));
            }
        }

        CL_DECLARE_CUSTOM_STRONG_SLOTS(JitCodeObject);
        CL_DECLARE_NATIVE_DESTROY(JitCodeObject, destroy);
        CL_DECLARE_STATIC_OBJECT_SIZE(JitCodeObject);

    private:
        CodeSlice code_slice_;
        MachineAddress interpreter_tail_entry_thunk_;
        std::span<std::byte> constant_pool_;
        size_t tagged_value_count_;
        size_t encoded_code_size_;
        FrameLayout frame_layout_;
        ReferenceMapTable reference_maps_;
        // Side exits embed the stable source address. Synthetic code may have
        // no source.
        MemberHeapPtr<const CodeObject> source_;
    };

}  // namespace cl::jit

#endif  // CL_JIT_CODE_OBJECT_H
