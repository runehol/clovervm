#ifndef CL_AST_VALIDATION_H
#define CL_AST_VALIDATION_H

#include "object_model/typed_value.h"

namespace cl
{
    class AstVector;

    [[nodiscard]] Expected<void> validate_ast(ThreadState *thread,
                                              const AstVector &av);
}  // namespace cl

#endif  // CL_AST_VALIDATION_H
