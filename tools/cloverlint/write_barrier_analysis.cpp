#include "write_barrier_analysis.h"
#include "clover_types.h"

#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/PrettyPrinter.h>
#include <llvm/Support/raw_ostream.h>
#include <optional>
#include <string>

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

        struct Write
        {
            const Expr *target;
            const Expr *value;
        };

        std::optional<Write> write(const Stmt *stmt)
        {
            if(auto *op = llvm::dyn_cast<CXXOperatorCallExpr>(stmt);
               op && op->getOperator() == OO_Equal && op->getNumArgs() == 2)
                return Write{op->getArg(0)->IgnoreParenImpCasts(),
                             op->getArg(1)};
            if(auto *call = llvm::dyn_cast<CXXMemberCallExpr>(stmt);
               call && call->getNumArgs() == 1 && call->getMethodDecl() &&
               call->getMethodDecl()->getOverloadedOperator() == OO_Equal)
                return Write{
                    call->getImplicitObjectArgument()->IgnoreParenImpCasts(),
                    call->getArg(0)};
            if(auto *op = llvm::dyn_cast<BinaryOperator>(stmt);
               op && op->getOpcode() == BO_Assign)
                return Write{op->getLHS()->IgnoreParenImpCasts(), op->getRHS()};
            return std::nullopt;
        }

        class StoreCheck
        {
            const FunctionDecl &fn;
            const FunctionCFG &flow;
            void diagnose(const MemberExpr *target, const Expr *value)
            {
                auto *field =
                    llvm::dyn_cast<FieldDecl>(target->getMemberDecl());
                if(!field || !slot(field->getType()) ||
                   !is_heap_object(
                       llvm::dyn_cast<CXXRecordDecl>(field->getParent())))
                    return;
                auto *base = target->getBase()->IgnoreParenImpCasts();
                // The allocator keeps this private and young throughout C++
                // construction. A store to a different owner still counts.
                if(llvm::isa<CXXConstructorDecl>(fn) &&
                   llvm::isa<CXXThisExpr>(base))
                    return;
                if(auto *ref = llvm::dyn_cast<DeclRefExpr>(base))
                    if(auto *var = llvm::dyn_cast<VarDecl>(ref->getDecl());
                       var && var->hasLocalStorage() &&
                       var->getType()->isRecordType())
                        return;
                auto &ctx = fn.getASTContext();
                auto &diag = ctx.getDiagnostics();
                auto warning = diag.getCustomDiagID(
                    DiagnosticsEngine::Warning,
                    "missing write barrier for '%0': owner may be unremembered "
                    "old and '%1' may be young");
                std::string child;
                llvm::raw_string_ostream out(child);
                value->printPretty(out, nullptr, ctx.getPrintingPolicy());
                diag.Report(target->getMemberLoc(), warning)
                    << field->getQualifiedNameAsString() << child;
            }

        public:
            StoreCheck(const FunctionDecl &fn, const FunctionCFG &flow)
                : fn(fn), flow(flow)
            {
            }
            void run()
            {
                for(auto *block: flow.reachable)
                    for(const auto &element: *block)
                        if(auto *stmt = flow.statement(element))
                            if(auto op = write(stmt))
                                if(auto *target =
                                       llvm::dyn_cast<MemberExpr>(op->target))
                                    diagnose(target, op->value);
            }
        };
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

    void check_write_barriers(const clang::FunctionDecl &fn,
                              const FunctionCFG &flow)
    {
        StoreCheck(fn, flow).run();
    }
}  // namespace cloverlint
