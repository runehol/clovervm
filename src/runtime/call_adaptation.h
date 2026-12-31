#ifndef CL_CALL_ADAPTATION_H
#define CL_CALL_ADAPTATION_H

#include "object_model/function_call_adaptation.h"
#include "util/compiler.h"
#include <cstdint>

namespace cl
{
    class CodeObject;
    class ThreadState;
    class Value;

    // Interpreter handler ABI. The accumulator carries the optional receiver
    // and the dispatch argument borrows the caller-owned positional or keyword
    // cache.
    using AdaptationEntry = Value(PRESERVE_NONE *)(Value, Value *,
                                                   const uint8_t *, void *,
                                                   CodeObject *, ThreadState *);

    AdaptationEntry positional_adaptation_entry(FunctionCallAdaptation kind);
    AdaptationEntry keyword_adaptation_entry(FunctionCallAdaptation kind);
    // Only valid for a populated call cache.
    FunctionCallAdaptation adaptation_kind(AdaptationEntry entry);
}  // namespace cl

#endif
