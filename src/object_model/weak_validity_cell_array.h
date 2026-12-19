#ifndef CL_WEAK_VALIDITY_CELL_ARRAY_H
#define CL_WEAK_VALIDITY_CELL_ARRAY_H

#include "memory/heap_reference_slot.h"
#include "memory/native_layout_declarations.h"
#include "object_model/heap_object.h"
#include "object_model/member.h"
#include "object_model/typed_value.h"
#include "object_model/validity_cell.h"
#include "object_model/value.h"
#include "object_model/vm_array_backing.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>

namespace cl
{
    class ThreadState;

    class WeakValidityCellArrayBacking : public HeapObject
    {
    public:
        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::WeakValidityCellArrayBacking;

        explicit WeakValidityCellArrayBacking(size_t capacity)
            : HeapObject(native_layout),
              capacity_value(TValue<SMI>::from_smi(static_cast<int64_t>(
                  detail::checked_vm_array_backing_count(capacity))))
        {
        }

        size_t capacity() const
        {
            return static_cast<size_t>(capacity_value.extract());
        }

        static size_t allocation_size_for(size_t capacity)
        {
            capacity = detail::checked_vm_array_backing_count(capacity);
            return detail::checked_vm_array_backing_add(
                CL_OFFSETOF(WeakValidityCellArrayBacking, elements),
                detail::checked_vm_array_backing_mul(
                    sizeof(ValidityCell *), std::max<size_t>(capacity, 1)));
        }

        static size_t
        object_size_in_bytes(const WeakValidityCellArrayBacking *backing)
        {
            return allocation_size_for(backing->capacity());
        }
        static size_t
        copy_size_in_bytes(const WeakValidityCellArrayBacking *backing)
        {
            return detail::checked_vm_array_backing_add(
                CL_OFFSETOF(WeakValidityCellArrayBacking, elements),
                detail::checked_vm_array_backing_mul(sizeof(ValidityCell *),
                                                     backing->capacity()));
        }

        size_t size() const { return size_value.extract(); }
        ValidityCell *at(size_t index) const
        {
            assert(index < size());
            return elements[index];
        }
        static constexpr bool may_initialize_young_references = false;

    private:
        friend class WeakValidityCellArray;

        void set_size(size_t n)
        {
            assert(n <= capacity());
            size_value = TValue<SMI>::from_smi(static_cast<int64_t>(n));
        }

        static gc::WeakRepairResult repair(WeakValidityCellArrayBacking &array,
                                           WeakResolver resolve);
        static void visit_weak_reference_units(HeapObject *object,
                                               WeakUnitVisitor visitor)
        {
            auto &array = *static_cast<WeakValidityCellArrayBacking *>(object);
            if(array.size())
                visitor(WeakRepairUnit::bind<repair>(array));
        }

        Member<TValue<SMI>> capacity_value;
        Member<TValue<SMI>> size_value{TValue<SMI>::from_smi(0)};
        ValidityCell *elements[1];

    public:
        CL_DECLARE_EMPTY_VALUE_SPAN(WeakValidityCellArrayBacking);
        CL_DECLARE_VISIT_WEAK_UNITS(WeakValidityCellArrayBacking,
                                    visit_weak_reference_units);
        CL_DECLARE_CUSTOM_OBJECT_SIZE(
            WeakValidityCellArrayBacking,
            WeakValidityCellArrayBacking::object_size_in_bytes);
        CL_DECLARE_CUSTOM_COPY_SIZE(
            WeakValidityCellArrayBacking,
            WeakValidityCellArrayBacking::copy_size_in_bytes);
    };

    class WeakValidityCellArray
    {
        using Backing = WeakValidityCellArrayBacking;

    public:
        static constexpr uint64_t embedded_value_count = 1;
        explicit WeakValidityCellArray(ThreadState *thread);
        WeakValidityCellArray(const WeakValidityCellArray &) = delete;
        WeakValidityCellArray &
        operator=(const WeakValidityCellArray &) = delete;

        size_t size() const { return backing->size(); }
        size_t capacity() const { return backing->capacity(); }

        void attach(ThreadState *thread, HeapObject *owner, ValidityCell *cell);
        void invalidate_all();

    private:
        void grow(ThreadState *thread, HeapObject *owner);
        MemberHeapPtr<Backing> backing;
    };
    static_assert(sizeof(WeakValidityCellArray) == sizeof(Value));

}  // namespace cl

#endif  // CL_WEAK_VALIDITY_CELL_ARRAY_H
