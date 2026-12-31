#ifndef CL_POSITIONAL_ADAPTATION_H
#define CL_POSITIONAL_ADAPTATION_H

#include "object_model/function_call_adaptation.h"
#include "util/compiler.h"
#include <cstdint>

namespace cl
{
    class CodeObject;
    class ThreadState;
    class Value;

    // Interpreter handler ABI. The accumulator carries the optional receiver
    // and the dispatch argument borrows the caller-owned positional cache.
    using AdaptationEntry = Value(PRESERVE_NONE *)(Value, Value *,
                                                   const uint8_t *, void *,
                                                   CodeObject *, ThreadState *);

    AdaptationEntry adaptation_entry(FunctionCallAdaptation kind);
    // Only valid for a populated positional cache.
    FunctionCallAdaptation adaptation_kind(AdaptationEntry entry);
}  // namespace cl

#endif
