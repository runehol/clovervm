#ifndef CL_CLOVERLINT_POINTER_PROVENANCE_H
#define CL_CLOVERLINT_POINTER_PROVENANCE_H

#include <clang/AST/Expr.h>
#include <optional>

namespace cloverlint
{
    // Storage means the address of an lvalue, Pointee the address held in
    // a pointer. In particular, loading a pointer field is not the same
    // operation as taking the address of that field.
    enum class AddressKind
    {
        Storage,
        Pointee
    };

    struct Address
    {
        const clang::Expr *expr;
        AddressKind kind;

        Address(const clang::Expr *e, AddressKind k)
            : expr(e->IgnoreParenImpCasts()), kind(k)
        {
        }

        // Follow one address-preserving operation. Each analysis decides
        // which fields, locals, casts and accessor results carry its facts.
        std::optional<Address> base() const
        {
            using namespace clang;
            if(kind == AddressKind::Storage)
            {
                if(!expr->isGLValue())
                    return std::nullopt;
                if(auto *op = llvm::dyn_cast<BinaryOperator>(expr);
                   op && op->isPtrMemOp())
                    return Address(op->getLHS(), op->getOpcode() == BO_PtrMemI
                                                     ? AddressKind::Pointee
                                                     : AddressKind::Storage);
                if(auto *member = llvm::dyn_cast<MemberExpr>(expr))
                {
                    auto *field =
                        llvm::dyn_cast<FieldDecl>(member->getMemberDecl());
                    if(field && !field->getType()->isReferenceType())
                        return Address(member->getBase(),
                                       member->isArrow()
                                           ? AddressKind::Pointee
                                           : AddressKind::Storage);
                }
                if(auto *op = llvm::dyn_cast<UnaryOperator>(expr);
                   op && op->getOpcode() == UO_Deref)
                    return Address(op->getSubExpr(), AddressKind::Pointee);
                if(auto *sub = llvm::dyn_cast<ArraySubscriptExpr>(expr))
                    return Address(sub->getBase(), AddressKind::Pointee);
            }
            else
            {
                if(expr->getType()->isArrayType())
                    return Address(expr, AddressKind::Storage);
                if(auto *op = llvm::dyn_cast<UnaryOperator>(expr);
                   op && op->getOpcode() == UO_AddrOf)
                    return Address(op->getSubExpr(), AddressKind::Storage);
                if(auto *op = llvm::dyn_cast<BinaryOperator>(expr);
                   op && op->isAdditiveOp() && op->getType()->isPointerType())
                    return Address(op->getLHS()->getType()->isPointerType()
                                       ? op->getLHS()
                                       : op->getRHS(),
                                   AddressKind::Pointee);
            }
            return std::nullopt;
        }
    };
}  // namespace cloverlint
#endif
