#ifndef CL_CLOVERLINT_CLOVER_TYPES_H
#define CL_CLOVERLINT_CLOVER_TYPES_H

#include <cstdint>

namespace clang
{
    class QualType;
    class Expr;
}  // namespace clang

namespace cloverlint
{
    enum class ReferenceKind : uint8_t
    {
        Untracked,
        Immediate,
        Snapshot,
        Handle,
    };
    ReferenceKind classify(clang::QualType type);
    bool is_snapshot_expression(const clang::Expr *expr);
}  // namespace cloverlint
#endif
