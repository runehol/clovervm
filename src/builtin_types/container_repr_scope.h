#ifndef CL_CONTAINER_REPR_SCOPE_H
#define CL_CONTAINER_REPR_SCOPE_H

#include "memory/root.h"
#include "runtime/thread_state.h"
#include <cassert>

namespace cl
{
    // Track only the active path. An element's repr may re-enter Python and
    // move containers, so borrow each caller's rooted receiver, not its
    // address.
    class ContainerReprScope
    {
    public:
        ContainerReprScope(ThreadState *thread, Borrowed<> receiver)
            : thread_(thread), receiver_(receiver),
              previous_(thread->container_repr_path_)
        {
            thread_->container_repr_path_ = this;
        }

        ContainerReprScope(const ContainerReprScope &) = delete;
        ContainerReprScope &operator=(const ContainerReprScope &) = delete;

        ~ContainerReprScope()
        {
            assert(thread_->container_repr_path_ == this);
            thread_->container_repr_path_ = previous_;
        }

        bool is_recursive() const
        {
            for(const ContainerReprScope *scope = previous_; scope;
                scope = scope->previous_)
            {
                if(scope->receiver_.value() == receiver_.value())
                    return true;
            }
            return false;
        }

    private:
        ThreadState *thread_;
        Borrowed<> receiver_;
        ContainerReprScope *previous_;
    };
}  // namespace cl

#endif  // CL_CONTAINER_REPR_SCOPE_H
