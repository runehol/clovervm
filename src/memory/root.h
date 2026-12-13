#ifndef CL_ROOT_H
#define CL_ROOT_H

#include "memory/root_policy.h"
#include "object_model/heap_ptr.h"
#include "object_model/typed_value.h"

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
        using ValueView = UnregisteredBorrowedStorage<Value>;
    }  // namespace root_detail

    // Registered cells must stay at a fixed address. Only a pure view can
    // be copied. Assigning a value always writes through to the same cell.
    template <typename T, typename Policy>
    requires(IsValueLikeConcept<T> && HasRawValueConcept<T> &&
             HasSemanticTypeConcept<T>)
    class Root : private root_detail::RootAllocation<Policy>
    {
    public:
        using semantic_type = typename T::semantic_type;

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

        explicit Root(std::same_as<T *> auto address)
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

        Root &operator=(T value)
        {
            if constexpr(root_detail::Owned<Policy> ||
                         std::same_as<Policy, root_detail::ValueView>)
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
        friend class Root<T, root_detail::StackOwned>;
        friend class Root<T, root_detail::RegisteredOwned>;
        friend class Root<T, root_detail::RegisteredBorrowedStorage<T>>;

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
        {
            policy_.heap_slot() = ptr;
            return *this;
        }
        HeapRoot &operator=(std::nullptr_t)
        {
            return *this = static_cast<T *>(nullptr);
        }
        HeapRoot &operator=(HeapPtr<T> ptr) { return *this = ptr.get(); }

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

    template <typename T = Value>
    using Borrowed = Root<T, root_detail::ValueView>;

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
