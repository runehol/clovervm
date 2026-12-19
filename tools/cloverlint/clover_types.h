#ifndef CL_CLOVERLINT_CLOVER_TYPES_H
#define CL_CLOVERLINT_CLOVER_TYPES_H

#include <cstdint>

namespace clang
{
    class CallExpr;
    class CXXRecordDecl;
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
    const clang::Expr *copy_source(const clang::Expr *expr);
    ReferenceKind classify(clang::QualType type);
    bool is_heap_object(const clang::CXXRecordDecl *record);
    bool returns_array_storage(const clang::CallExpr *call);
    bool has_stable_factory_result(const clang::CallExpr *call);
    bool has_stable_result(const clang::CallExpr *call);
    const clang::Expr *identity_source(const clang::CallExpr *call);
    bool is_snapshot_expression(const clang::Expr *expr);
}  // namespace cloverlint
#endif
