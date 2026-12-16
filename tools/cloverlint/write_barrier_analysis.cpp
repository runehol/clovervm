#include "write_barrier_analysis.h"
#include "clover_types.h"

#include <clang/AST/DeclTemplate.h>

namespace cloverlint
{
    namespace
    {
        using namespace clang;

        bool slot(QualType type)
        {
            auto *record = type->getAsCXXRecordDecl();
            if(!record || !record->getIdentifier())
                return false;
            auto name = record->getName();
            return (name == "Member" || name == "MemberHeapPtr") &&
                   (record->getQualifiedNameAsString() == "cl::Member" ||
                    record->getQualifiedNameAsString() == "cl::MemberHeapPtr");
        }

        const CXXRecordDecl *payload(QualType type)
        {
            if(type->isPointerType())
                return type->getPointeeType()->getAsCXXRecordDecl();
            auto *record = type->getAsCXXRecordDecl();
            auto *spec =
                llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(record);
            if(spec && spec->getQualifiedNameAsString() == "cl::TValue")
                return spec->getTemplateArgs()[0]
                    .getAsType()
                    ->getAsCXXRecordDecl();
            return record;
        }

    }  // namespace

    void StoreCandidates::observe(const clang::Stmt *stmt)
    {
        using namespace clang;
        auto *expr = llvm::dyn_cast<Expr>(stmt);
        if(!expr || expr->isTypeDependent() || expr->getType().isNull())
            return;
        auto type = expr->getType();
        if(!traced_slot)
        {
            traced_slot = slot(type);
            if(auto *ctor = llvm::dyn_cast<CXXConstructExpr>(expr))
                traced_slot |=
                    ctor->getConstructor()->isCopyOrMoveConstructor();
            if(auto *call = llvm::dyn_cast<CallExpr>(expr))
            {
                auto *callee = call->getDirectCallee();
                if(!callee || callee->getOverloadedOperator() == OO_Equal)
                    traced_slot = true;
                else if(callee->getIdentifier())
                {
                    auto name = callee->getName();
                    traced_slot |=
                        name.contains("memcpy") || name.contains("memmove");
                }
            }
        }
        if(!heap_pointer && type->isPointerType())
            heap_pointer = is_heap_object(payload(type));
        if(!managed_value && type->isRecordType())
            managed_value = classify(type) != ReferenceKind::Untracked;
    }

}  // namespace cloverlint
