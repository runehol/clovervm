#ifndef CL_BORROWED_FWD_H
#define CL_BORROWED_FWD_H

#include "object_model/typed_value.h"

namespace cl
{
    namespace root_detail
    {
        template <typename Slot> class UnregisteredBorrowedStorage;
        using ValueView = UnregisteredBorrowedStorage<Value>;
    }  // namespace root_detail

    template <typename T, typename Policy>
    requires(IsValueLikeConcept<T> && HasRawValueConcept<T> &&
             HasSemanticTypeConcept<T>)
    class Root;

    template <typename T = Value>
    using Borrowed = Root<T, root_detail::ValueView>;
}  // namespace cl

#endif  // CL_BORROWED_FWD_H
