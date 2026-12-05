#ifndef CL_JIT_CODE_OBJECT_H
#define CL_JIT_CODE_OBJECT_H

#include "jit/code_cache_types.h"
#include "memory/native_layout_declarations.h"
#include "object_model/heap_object.h"
#include "object_model/value.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace cl::jit
{
    class JitCodeObject : public HeapObject
    {
    public:
        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::JitCodeObject;

        JitCodeObject(CodeSlice code,
                      MachineAddress interpreter_tail_entry_thunk,
                      std::span<std::byte> constant_pool,
                      size_t tagged_value_count, size_t encoded_code_size,
                      uint32_t managed_frame_spill_extent);

        const CodeSlice &code() const { return code_; }
        MachineAddress entry() const { return code_.execute_address(); }
        MachineAddress interpreter_tail_entry_thunk() const
        {
            return interpreter_tail_entry_thunk_;
        }
        size_t encoded_code_size() const { return encoded_code_size_; }
        uint32_t managed_frame_spill_extent() const
        {
            return managed_frame_spill_extent_;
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

        static void release_managed_references(HeapObject *obj);
        static void destroy(HeapObject *obj);
        template <typename Visitor>
        void visit_custom_strong_slots(Visitor &&visitor)
        {
            for(Value &value: tagged_values())
            {
                visitor(HeapReferenceSlot(&value));
            }
        }

        CL_DECLARE_CUSTOM_RELEASE(JitCodeObject, release_managed_references);
        CL_DECLARE_NATIVE_DESTROY(JitCodeObject, destroy);
        CL_DECLARE_STATIC_OBJECT_SIZE(JitCodeObject);

    private:
        CodeSlice code_;
        MachineAddress interpreter_tail_entry_thunk_;
        std::span<std::byte> constant_pool_;
        size_t tagged_value_count_;
        size_t encoded_code_size_;
        uint32_t managed_frame_spill_extent_;
    };

}  // namespace cl::jit

#endif  // CL_JIT_CODE_OBJECT_H
