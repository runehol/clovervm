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

    using InterpreterEntry = Value(PRESERVE_NONE *)(Value, Value *,
                                                    const uint8_t *, void *,
                                                    CodeObject *,
                                                    ThreadState *);

    // The accumulator carries the optional receiver. The dispatch argument
    // carries the resolved Function *, and the code argument borrows the
    // caller-owned cache. Recover the caller's code object from its frame.
    using AdaptationEntry = InterpreterEntry;

    enum class ExpandedCallAdaptation : uint8_t
    {
        Direct,
        General,
    };

    AdaptationEntry positional_adaptation_entry(FunctionCallAdaptation kind);
    AdaptationEntry keyword_adaptation_entry(FunctionCallAdaptation kind);
    AdaptationEntry expanded_adaptation_entry(ExpandedCallAdaptation kind);

    // Only valid for a populated positional or explicit keyword cache.
    FunctionCallAdaptation adaptation_kind(AdaptationEntry entry);
    // Only valid for a populated expanded cache.
    ExpandedCallAdaptation expanded_adaptation_kind(AdaptationEntry entry);
}  // namespace cl

#endif
