#include "clover_types.h"

#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>

namespace cloverlint
{
    ReferenceKind classify(clang::QualType type)
    {
        if(type->isPointerType() &&
           is_heap_object(type->getPointeeType()->getAsCXXRecordDecl()))
            return ReferenceKind::Snapshot;

        auto *record = type->getAsCXXRecordDecl();
        if(!record)
            return ReferenceKind::Untracked;

        auto name = record->getQualifiedNameAsString();
        if(name == "cl::Value")
            return ReferenceKind::Snapshot;
        if(name == "cl::Root" || name == "cl::HeapRoot")
            return ReferenceKind::Handle;
        if(name != "cl::TValue")
            return ReferenceKind::Untracked;

        auto *specialization =
            llvm::dyn_cast<clang::ClassTemplateSpecializationDecl>(record);
        if(specialization)
        {
            auto *payload = specialization->getTemplateArgs()[0]
                                .getAsType()
                                ->getAsTagDecl();
            if(payload)
            {
                auto semantic = payload->getQualifiedNameAsString();
                if(semantic == "cl::SMI" || semantic == "cl::Bool" ||
                   semantic == "cl::None")
                    return ReferenceKind::Immediate;
            }
        }
        return ReferenceKind::Snapshot;
    }

    bool is_heap_object(const clang::CXXRecordDecl *record)
    {
        if(!record || !record->hasDefinition())
            return false;
        if(record->getQualifiedNameAsString() == "cl::HeapObject")
            return true;
        for(const auto &base: record->getDefinition()->bases())
            if(is_heap_object(base.getType()->getAsCXXRecordDecl()))
                return true;
        return false;
    }

    bool returns_array_storage(const clang::CallExpr *call)
    {
        auto *method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            call->getDirectCallee());
        if(!method)
            return false;
        auto owner = method->getParent()->getQualifiedNameAsString();
        if(owner != "cl::RawArray" && owner != "cl::ValueArray")
            return false;
        // RawArray returns elements by reference. ValueArray returns copies.
        if(method->getReturnType()->isReferenceType())
            return true;
        auto name = method->getNameAsString();
        return method->getReturnType()->isPointerType() &&
               (name == "data" || name == "begin" || name == "end");
    }

    // These factories encode the entire result in the tagged word.
    // Only the result is immediate. The arguments still need checking.
    static bool is_inline_value(const clang::Expr *expr)
    {
        auto *call = llvm::dyn_cast<clang::CallExpr>(
            expr->IgnoreUnlessSpelledInSource());
        if(!call)
            return false;
        auto *method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            call->getDirectCallee());
        if(!method || !method->isStatic() || !method->getIdentifier() ||
           method->getParent()->getQualifiedNameAsString() != "cl::Value")
            return false;
        auto name = method->getName();
        return name == "from_smi" || name == "True" || name == "False" ||
               name == "None" || name == "NotImplemented" ||
               name == "Ellipsis" || name == "not_present";
    }

    bool is_snapshot_expression(const clang::Expr *expr)
    {
        if(auto *cast = llvm::dyn_cast<clang::ImplicitCastExpr>(expr);
           cast && cast->getCastKind() == clang::CK_NullToPointer)
            return false;
        if(classify(expr->getType()) == ReferenceKind::Snapshot)
            return !is_inline_value(expr);

        // A freshly extracted pointer can outlive its slot's contents even
        // within one expression. Do not classify arbitrary native pointers.
        if(!expr->getType()->isPointerType())
            return false;
        auto *call = llvm::dyn_cast<clang::CXXMemberCallExpr>(
            expr->IgnoreParenImpCasts());
        if(!call || !call->getMethodDecl())
            return false;
        auto method = call->getMethodDecl()->getNameAsString();
        auto owner = classify(call->getObjectType());
        return (owner == ReferenceKind::Handle ||
                owner == ReferenceKind::Snapshot) &&
               (method == "extract" || method == "get" || method == "get_ptr");
    }
}  // namespace cloverlint
