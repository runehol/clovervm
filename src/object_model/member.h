#ifndef CL_MEMBER_H
#define CL_MEMBER_H

#include "memory/borrowed_fwd.h"
#include "object_model/heap_ptr.h"
#include "object_model/typed_value.h"
#include <type_traits>

namespace cl
{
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

        Member &operator=(T value)
        {
            value_ = value;
            return *this;
        }

        // The owner must keep this cell traced and at a fixed address
        // through the last use of the view, including across safepoints.
        [[nodiscard]] Borrowed<T> borrow() const &
        {
            return Borrowed<T>(&value_);
        }
        Borrowed<T> borrow() const && = delete;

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

#endif  // CL_MEMBER_H
