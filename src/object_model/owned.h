#ifndef CL_OWNED_H
#define CL_OWNED_H

#include "object_model/heap_ptr.h"
#include "object_model/typed_value.h"
#include <type_traits>

namespace cl
{
    template <typename T> class Member;

    // Storage only. Keeping an Owned value does not register a GC root.
    template <typename T> class Owned
    {
    public:
        using semantic_type = typename T::semantic_type;

        Owned()
        requires(std::is_default_constructible_v<T> &&
                 !std::is_same_v<T, Value>)
            : value_()
        {
        }
        explicit Owned(T value) : value_(value) {}
        explicit Owned(const Member<T> &other) : Owned(other.value()) {}

        Owned &operator=(T value)
        {
            value_ = value;
            return *this;
        }

        Owned &operator=(const Member<T> &other)
        {
            return *this = other.value();
        }

        T value() const { return value_; }
        T operator*() const { return value(); }
        operator T() const { return value(); }
        Value raw_value() const { return value_.raw_value(); }

        decltype(auto) extract() const
        requires requires(const T &value) { value.extract(); }
        {
            return value_.extract();
        }

    private:
        T value_;
    };

    template <typename T> class Member
    {
    public:
        using semantic_type = typename T::semantic_type;

        // TODO(write-barrier): Remember old owners receiving young values
        // through initialization, copy assignment or a direct store.
        Member()
        requires(std::is_default_constructible_v<T> &&
                 !std::is_same_v<T, Value>)
            : value_()
        {
        }
        explicit Member(T value) : value_(value) {}
        explicit Member(const Owned<T> &other) : Member(other.value()) {}

        Member &operator=(T value)
        {
            value_ = value;
            return *this;
        }

        Member &operator=(const Owned<T> &other)
        {
            return *this = other.value();
        }

        T value() const { return value_; }
        T operator*() const { return value(); }
        operator T() const { return value(); }
        Value raw_value() const { return value_.raw_value(); }

        decltype(auto) extract() const
        requires requires(const T &value) { value.extract(); }
        {
            return value_.extract();
        }

    private:
        T value_;
    };

}  // namespace cl

#endif  // CL_OWNED_H
