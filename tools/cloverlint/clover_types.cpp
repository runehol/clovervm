#include "clover_types.h"

#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>

namespace cloverlint
{
    const clang::Expr *copy_source(const clang::Expr *expr)
    {
        using namespace clang;
        if(!expr)
            return nullptr;
        expr = expr->IgnoreParenImpCasts();
        if(auto *tmp = llvm::dyn_cast<MaterializeTemporaryExpr>(expr))
            return copy_source(tmp->getSubExpr());
        if(auto *cast = llvm::dyn_cast<ExplicitCastExpr>(expr);
           cast && (cast->getCastKind() == CK_ConstructorConversion ||
                    cast->getCastKind() == CK_NoOp))
            return copy_source(cast->getSubExpr());
        if(auto *ctor = llvm::dyn_cast<CXXConstructExpr>(expr);
           ctor && ctor->getConstructor()->isCopyOrMoveConstructor())
            return copy_source(ctor->getArg(0));
        return expr;
    }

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

    // Trust the result only. Argument evaluation and the call itself can
    // still invalidate other snapshots.
    bool has_stable_factory_result(const clang::CallExpr *call)
    {
        auto *fn = call->getDirectCallee();
        if(!fn || !fn->getIdentifier())
            return false;
        auto *method = llvm::dyn_cast<clang::CXXMethodDecl>(fn);
        if(!method)
            return fn->getQualifiedNameAsString() == "cl::interned_string";
        auto owner = method->getParent()->getQualifiedNameAsString();
        auto name = method->getName();
        if(owner == "cl::VirtualMachine")
            return name == "get_or_create_interned_string_raw" ||
                   name == "get_or_create_interned_string_value" ||
                   name == "make_immortal_internal_raw" ||
                   name == "make_immortal_internal_value" ||
                   name == "make_immortal_object_raw" ||
                   name == "make_immortal_object_value";
        if(!method->isStatic() ||
           (owner != "cl::Value" && owner != "cl::TValue"))
            return false;
        return name == "from_smi" || name == "True" || name == "False" ||
               name == "None" || name == "NotImplemented" ||
               name == "Ellipsis" || name == "not_present" ||
               name == "exception_marker";
    }

    bool has_stable_result(const clang::CallExpr *call)
    {
        if(has_stable_factory_result(call))
            return true;
        // Only the stale-value check relies on today's bootstrap placement.
        auto *method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            call->getDirectCallee());
        return method && method->getIdentifier() &&
               (method->getName() == "sys_module" ||
                method->getName() == "imported_modules") &&
               method->getParent()->getQualifiedNameAsString() ==
                   "cl::VirtualMachine";
    }

    const clang::Expr *identity_source(const clang::CallExpr *call)
    {
        auto *method = llvm::dyn_cast_or_null<clang::CXXMethodDecl>(
            call->getDirectCallee());
        if(!method || !method->getIdentifier())
            return nullptr;
        auto owner = method->getParent()->getQualifiedNameAsString();
        auto name = method->getName();
        if(owner == "cl::Root")
        {
            // A view is stable only if the VM accessor supplying it is
            // itself trusted. Arbitrary root snapshots are movable.
            if(auto *member = llvm::dyn_cast<clang::CXXMemberCallExpr>(call);
               member &&
               (name == "extract" || name == "raw_value" || name == "value"))
                return member->getImplicitObjectArgument();
            return nullptr;
        }
        if(owner != "cl::Value" && owner != "cl::TValue")
            return nullptr;
        if(method->isStatic() && call->getNumArgs() == 1 &&
           (name == "from_oop" || name == "from_value_assumed" ||
            name == "from_value_unchecked"))
            return call->getArg(0);
        if(auto *member = llvm::dyn_cast<clang::CXXMemberCallExpr>(call);
           member && (name == "extract" || name == "raw_value"))
            return member->getImplicitObjectArgument();
        return nullptr;
    }

    bool is_snapshot_expression(const clang::Expr *expr)
    {
        if(auto *cast = llvm::dyn_cast<clang::ImplicitCastExpr>(expr);
           cast && cast->getCastKind() == clang::CK_NullToPointer)
            return false;
        if(classify(expr->getType()) == ReferenceKind::Snapshot)
            return true;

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
