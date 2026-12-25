#ifndef CL_JIT_CONTROL_FLOW_GRAPH_ID_H
#define CL_JIT_CONTROL_FLOW_GRAPH_ID_H

#include "util/dense_id.h"

namespace cl::jit
{
    class ControlFlowGraph;

    using ControlFlowGraphId = DenseId<ControlFlowGraph>;
}  // namespace cl::jit

#endif  // CL_JIT_CONTROL_FLOW_GRAPH_ID_H
