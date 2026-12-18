#ifndef CL_ROOT_H
#define CL_ROOT_H

#include "memory/borrowed_fwd.h"
#include "memory/root_policy.h"
#include "object_model/heap_ptr.h"
#include "object_model/typed_value.h"

#include <cassert>
#include <concepts>
#include <cstddef>
#include <type_traits>

namespace cl
{
    namespace root_detail
    {
        template <typename Policy>
        concept Owned = std::same_as<Policy, StackOwned> ||
                        std::same_as<Policy, RegisteredOwned>;

        // Only intrusive stack nodes prohibit direct allocation.
        template <typename Policy> struct RootAllocation
        {
        };
        template <> struct RootAllocation<StackOwned>
        {
            void *operator new(size_t) = delete;
            void *operator new[](size_t) = delete;
        };
    }  // namespace root_detail

    // Registered cells must stay at a fixed address. Only a pure view can
    // be copied. Pure views can read the cell but cannot replace its value.
    template <typename T, typename Policy>
    requires(IsValueLikeConcept<T> && HasRawValueConcept<T> &&
             HasSemanticTypeConcept<T>)
    class Root : private root_detail::RootAllocation<Policy>
    {
    public:
        using semantic_type = typename T::semantic_type;

    private:
        using ValueBorrow = Root<Value, root_detail::ValueView>;
        static constexpr bool typed_borrow =
            std::same_as<Policy, root_detail::ValueView> &&
            std::same_as<T, TValue<semantic_type>>;

    public:
        // Validate the current value once, then keep the original cell.
        // All aliases must preserve its type for the lifetime of the view.
        [[nodiscard]] static Expected<Root, false>
        from_value_checked(ThreadState *thread, ValueBorrow value)
        requires typed_borrow
        {
            if(T::from_value_checked(thread, value.value()).has_exception())
                return Expected<Root>::propagate_exception(thread);
            return Expected<Root>::ok(from_value_unchecked(value));
        }

        [[nodiscard]] static Expected<Root, false>
        from_value_or_raise(ThreadState *thread, ValueBorrow value,
                            const wchar_t *type_name, const wchar_t *message)
        requires typed_borrow
        {
            if(T::from_value_or_raise(thread, value.value(), type_name, message)
                   .has_exception())
                return Expected<Root>::propagate_exception(thread);
            return Expected<Root>::ok(from_value_unchecked(value));
        }

        static Root from_value_assumed(ValueBorrow value)
        requires typed_borrow
        {
            (void)T::from_value_assumed(value.value());
            return from_value_unchecked(value);
        }

        static Root from_value_unchecked(ValueBorrow value)
        requires typed_borrow
        {
            return Root(value.policy_);
        }

        Root(const Root &) = default;
        Root &operator=(const Root &) = delete;

        explicit Root(ThreadState *thread)
        requires(root_detail::Owned<Policy> &&
                 std::is_default_constructible_v<T> && !std::same_as<T, Value>)
            : Root(thread, T{})
        {
        }

        Root(ThreadState *thread, T value)
        requires root_detail::Owned<Policy>
            : policy_(thread, value.raw_value())
        {
        }

        Root(ThreadState *thread, std::same_as<T *> auto address)
        requires std::same_as<Policy, root_detail::RegisteredBorrowedStorage<T>>
            : policy_(thread, address)
        {
        }

        explicit Root(const std::same_as<T> auto *address)
        requires std::same_as<Policy, root_detail::ValueView>
            : policy_(address)
        {
        }

        [[nodiscard]] Root<T, root_detail::ValueView> borrow() &
        requires(!std::same_as<Policy, root_detail::ValueView>)
        {
            return Root<T, root_detail::ValueView>(
                root_detail::ValueView(&policy_.value_slot()));
        }

        // The owner must keep the optional populated for the entire borrow.
        [[nodiscard]] auto unwrap() const
        requires(std::same_as<Policy, root_detail::ValueView> &&
                 std::same_as<T, Optional<typename T::value_type>>)
        {
            assert(value().has_value());
            return Borrowed<typename T::value_type>(policy_);
        }

        // Widen the view without loading the cell. Writes through any alias
        // must still preserve the cell's semantic type.
        [[nodiscard]] ValueBorrow raw_borrow() const
        requires(typed_borrow || std::same_as<Root, ValueBorrow>)
        {
            return ValueBorrow(policy_);
        }

        Root &operator=(T value)
        requires(!std::same_as<Policy, root_detail::ValueView>)
        {
            if constexpr(root_detail::Owned<Policy>)
                policy_.value_slot() = value.raw_value();
            else
                policy_.value_slot() = value;
            return *this;
        }

        Value raw_value() const { return policy_.value_slot().raw_value(); }

        T value() const
        {
            if constexpr(root_detail::Owned<Policy> ||
                         std::same_as<Policy, root_detail::ValueView>)
                return T::from_value_unchecked(policy_.value_slot());
            else
                return policy_.value_slot();
        }
        T operator*() const { return value(); }
        operator T() const { return value(); }

        decltype(auto) extract() const
        requires requires(const T &value) { value.extract(); }
        {
            return value().extract();
        }

    private:
        template <typename U, typename P>
        requires(IsValueLikeConcept<U> && HasRawValueConcept<U> &&
                 HasSemanticTypeConcept<U>)
        friend class Root;

        explicit Root(root_detail::ValueView view)
        requires std::same_as<Policy, root_detail::ValueView>
            : policy_(view)
        {
        }

        Policy policy_;
    };

    template <typename T, typename Policy>
    requires std::convertible_to<T *, HeapObject *>
    class HeapRoot : private root_detail::RootAllocation<Policy>
    {
        static constexpr bool writable =
            !std::same_as<Policy,
                          root_detail::UnregisteredBorrowedStorage<T *>>;

    public:
        HeapRoot(const HeapRoot &) = default;
        HeapRoot &operator=(const HeapRoot &) = delete;

        explicit HeapRoot(ThreadState *thread)
        requires root_detail::Owned<Policy>
            : HeapRoot(thread, nullptr)
        {
        }

        HeapRoot(ThreadState *thread, T *ptr)
        requires root_detail::Owned<Policy>
            : policy_(thread, ptr)
        {
        }

        HeapRoot(ThreadState *thread, HeapPtr<T> ptr)
        requires root_detail::Owned<Policy>
            : HeapRoot(thread, ptr.get())
        {
        }

        HeapRoot(ThreadState *thread, std::same_as<T **> auto address)
        requires std::same_as<Policy,
                              root_detail::RegisteredBorrowedStorage<T *>>
            : policy_(thread, address)
        {
        }

        explicit HeapRoot(std::same_as<T **> auto address)
        requires std::same_as<Policy,
                              root_detail::UnregisteredBorrowedStorage<T *>>
            : policy_(address)
        {
        }

        HeapRoot &operator=(T *ptr)
        requires writable
        {
            policy_.heap_slot() = ptr;
            return *this;
        }
        HeapRoot &operator=(std::nullptr_t)
        requires writable
        {
            return *this = static_cast<T *>(nullptr);
        }
        HeapRoot &operator=(HeapPtr<T> ptr)
        requires writable
        {
            return *this = ptr.get();
        }

        T *get() const { return static_cast<T *>(policy_.heap_slot()); }
        T *extract() const { return get(); }
        T *operator->() const { return get(); }
        explicit operator bool() const { return get() != nullptr; }
        operator HeapPtr<T>() const { return HeapPtr<T>(get()); }
        bool operator==(std::nullptr_t) const { return get() == nullptr; }
        bool operator!=(std::nullptr_t) const { return get() != nullptr; }

    private:
        Policy policy_;
    };

    template <typename T = Value>
    using StackRoot = Root<T, root_detail::StackOwned>;

    template <typename T = Value>
    using RegisteredRoot = Root<T, root_detail::RegisteredOwned>;

    template <typename T = Value>
    using RegisteredBorrowedRoot =
        Root<T, root_detail::RegisteredBorrowedStorage<T>>;

    template <typename T = HeapObject>
    using StackHeapRoot = HeapRoot<T, root_detail::StackOwned>;

    template <typename T = HeapObject>
    using RegisteredHeapRoot = HeapRoot<T, root_detail::RegisteredOwned>;

    template <typename T = HeapObject>
    using RegisteredBorrowedHeapRoot =
        HeapRoot<T, root_detail::RegisteredBorrowedStorage<T *>>;

    template <typename T = HeapObject>
    using BorrowedHeap =
        HeapRoot<T, root_detail::UnregisteredBorrowedStorage<T *>>;
}  // namespace cl

#endif  // CL_ROOT_H
