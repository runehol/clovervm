#ifndef CL_ROOT_POLICY_H
#define CL_ROOT_POLICY_H

#include "runtime/thread_state.h"

#include <cassert>
#include <concepts>
#include <cstddef>
#include <type_traits>

namespace cl::root_detail
{
    // Only the typing wrapper selects a member. GC visits the word by address.
    union Cell
    {
        Value value;
        HeapObject *heap;
    };

    static_assert(sizeof(Cell) == sizeof(Value));
    static_assert(sizeof(Cell) == sizeof(HeapObject *));

    class StackOwned
    {
    public:
        StackOwned(ThreadState *thread, Value value)
            : StackOwned(thread, Cell{.value = value})
        {
        }
        StackOwned(ThreadState *thread, HeapObject *heap)
            : StackOwned(thread, Cell{.heap = heap})
        {
        }
        ~StackOwned()
        {
            assert(thread_->stack_roots_ == this);
            thread_->stack_roots_ = previous_;
        }
        StackOwned(const StackOwned &) = delete;
        StackOwned &operator=(const StackOwned &) = delete;

        Value &value_slot() { return cell_.value; }
        const Value &value_slot() const { return cell_.value; }
        HeapObject *&heap_slot() { return cell_.heap; }
        HeapObject *heap_slot() const { return cell_.heap; }

    private:
        StackOwned(ThreadState *thread, Cell cell)
            : cell_(cell), thread_(thread), previous_(thread->stack_roots_)
        {
            static_assert(offsetof(StackOwned, cell_) == 0);
            thread_->stack_roots_ = this;
        }

        Cell cell_;
        ThreadState *thread_;
        StackOwned *previous_;
        friend class cl::ThreadState;
    };

    class RegisteredOwned
    {
    public:
        RegisteredOwned(ThreadState *thread, Value value)
            : RegisteredOwned(thread, Cell{.value = value})
        {
        }
        RegisteredOwned(ThreadState *thread, HeapObject *heap)
            : RegisteredOwned(thread, Cell{.heap = heap})
        {
        }
        ~RegisteredOwned() { thread_->unregister_root(&cell_); }
        RegisteredOwned(const RegisteredOwned &) = delete;
        RegisteredOwned &operator=(const RegisteredOwned &) = delete;

        Value &value_slot() { return cell_.value; }
        const Value &value_slot() const { return cell_.value; }
        HeapObject *&heap_slot() { return cell_.heap; }
        HeapObject *heap_slot() const { return cell_.heap; }

    private:
        RegisteredOwned(ThreadState *thread, Cell cell)
            : cell_(cell), thread_(thread)
        {
            static_assert(offsetof(RegisteredOwned, cell_) == 0);
            thread_->register_root(&cell_);
        }

        Cell cell_;
        ThreadState *thread_;
    };

    // Preserve the exact external cell type. In particular, a derived pointer
    // variable cannot be accessed through a HeapObject **.
    template <typename Slot> class UnregisteredBorrowedStorage
    {
        static_assert(!std::is_const_v<Slot> && !std::is_volatile_v<Slot>);
        static_assert(sizeof(Slot) == sizeof(Cell));
        static_assert(IsValueLike<Slot>::value ||
                      (std::is_pointer_v<Slot> &&
                       std::is_convertible_v<Slot, HeapObject *>));

    public:
        explicit UnregisteredBorrowedStorage(Slot *address) : address_(address)
        {
            assert(address != nullptr);
        }
        // A pure value view can also address the Value subobject of a typed
        // external slot. An owning root already stores a Value directly.
        template <typename T>
        explicit UnregisteredBorrowedStorage(T *address)
        requires(std::same_as<Slot, Value> && IsValueLikeConcept<T> &&
                 !std::same_as<T, Value>)
        {
            assert(address != nullptr);
            address_ = &address->value_;
        }

        Slot &value_slot()
        requires(!std::is_pointer_v<Slot>)
        {
            return *address_;
        }
        const Slot &value_slot() const
        requires(!std::is_pointer_v<Slot>)
        {
            return *address_;
        }
        Slot &heap_slot()
        requires std::is_pointer_v<Slot>
        {
            return *address_;
        }
        Slot heap_slot() const
        requires std::is_pointer_v<Slot>
        {
            return *address_;
        }

    private:
        Slot *address_;
        template <typename> friend class RegisteredBorrowedStorage;
    };

    template <typename Slot> class RegisteredBorrowedStorage
    {
    public:
        RegisteredBorrowedStorage(ThreadState *thread, Slot *address)
            : view_(address), thread_(thread)
        {
            thread_->register_root(address);
        }
        ~RegisteredBorrowedStorage()
        {
            thread_->unregister_root(view_.address_);
        }
        RegisteredBorrowedStorage(const RegisteredBorrowedStorage &) = delete;
        RegisteredBorrowedStorage &
        operator=(const RegisteredBorrowedStorage &) = delete;

        Slot &value_slot()
        requires(!std::is_pointer_v<Slot>)
        {
            return view_.value_slot();
        }
        const Slot &value_slot() const
        requires(!std::is_pointer_v<Slot>)
        {
            return view_.value_slot();
        }
        Slot &heap_slot()
        requires std::is_pointer_v<Slot>
        {
            return view_.heap_slot();
        }
        Slot heap_slot() const
        requires std::is_pointer_v<Slot>
        {
            return view_.heap_slot();
        }

    private:
        UnregisteredBorrowedStorage<Slot> view_;
        ThreadState *thread_;
    };
}  // namespace cl::root_detail

#endif  // CL_ROOT_POLICY_H
