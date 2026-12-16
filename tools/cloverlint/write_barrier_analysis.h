#ifndef CL_CLOVERLINT_WRITE_BARRIER_ANALYSIS_H
#define CL_CLOVERLINT_WRITE_BARRIER_ANALYSIS_H

#include "function_cfg.h"

namespace cloverlint
{
    struct StoreCandidates
    {
        bool managed_value = false;
        bool heap_pointer = false;
        bool traced_slot = false;

        void observe(const clang::Stmt *stmt);
        bool any() const
        {
            return managed_value || heap_pointer || traced_slot;
        }
    };

    void check_write_barriers(const clang::FunctionDecl &fn,
                              const FunctionCFG &flow);
}  // namespace cloverlint
#endif
