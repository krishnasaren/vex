// src/Sema/Check/CheckLambda.cpp — lambdas, captures and closure escape analysis.
#include "vex/Sema/Checker.h"

#include <algorithm>

namespace vex::sema {

// A variable declared in an enclosing function is captured by every lambda between the use
// and the declaration (nested lambdas forward captures outwards).
void Checker::noteCapture(Entity* en) {
    if (!en || !fn_ || en->fnId == 0 || en->fnId == fn_->id) return;
    bool found = false;
    for (FnContext* c = fn_; c; c = c->parent) {
        if (c->id == en->fnId) { found = true; break; }
    }
    if (!found) return;
    for (FnContext* c = fn_; c && c->id != en->fnId; c = c->parent) {
        if (!c->lambda) continue;
        auto& caps = c->lambda->captures;
        if (std::find(caps.begin(), caps.end(), en) == caps.end()) caps.push_back(en);
    }
}

const Type* Checker::checkLambda(ExprNode*& e, LambdaExpr* l, const Type* expected) {
    if (l->isAsync || l->isGenerator) { unsupported(e->location(), "async / generator lambdas"); return T_.errorTy(); }
    const Type* expFn = (expected && expected->isFn()) ? expected : nullptr;
    if (expFn && expFn->elems.size() != l->params.size()) {
        err(DiagID::TYPE_WrongArgCount, e->location(),
            "this lambda takes " + std::to_string(l->params.size()) + " parameter(s) but " +
            expFn->toString() + " expects " + std::to_string(expFn->elems.size()));
        expFn = nullptr;
    }

    std::vector<const Type*> ptypes;
    for (size_t i = 0; i < l->params.size(); ++i) {
        auto& p = l->params[i];
        const Type* pt = nullptr;
        if (p.type) pt = resolveType(p.type);
        else if (expFn && !containsParam(expFn->elems[i])) pt = expFn->elems[i];
        if (!pt) {
            err(DiagID::TYPE_CannotInfer, p.loc, "cannot infer the type of lambda parameter '" + std::string(p.name) +
                "'; annotate it or give the lambda a context with a known function type (RULE L2)");
            pt = T_.errorTy();
        }
        ptypes.push_back(pt);
    }

    const Type* declRet = l->returnType ? resolveType(l->returnType) : nullptr;
    const Type* retHint = declRet;
    if (!retHint && expFn && expFn->ret && !containsParam(expFn->ret)) retHint = expFn->ret;

    LambdaInfo& info = prog_.lambdas[l];
    info = LambdaInfo{};
    info.mode = l->isMoveCapture ? 2 : l->isCopyCapture ? 1 : 0;

    FnContext lctx;
    lctx.parent = fn_;
    lctx.fn = fn_ ? fn_->fn : nullptr;
    lctx.returnType = retHint;
    lctx.inferReturn = retHint == nullptr;
    lctx.lambda = &info;
    lctx.inUnsafe = fn_ ? fn_->inUnsafe : false;
    FnContext* saved = fn_;
    fn_ = &lctx;
    pushScope();

    for (size_t i = 0; i < l->params.size(); ++i) {
        auto& p = l->params[i];
        if (p.pattern) {
            Entity* pe = declareLocal("", ptypes[i], false, EntityKind::Param, &p, p.loc);
            info.params.push_back(pe);
            checkPattern(p.pattern, ptypes[i], false);
        } else {
            info.params.push_back(declareLocal(p.name, ptypes[i], true, EntityKind::Param, &p, p.loc));
        }
    }

    const Type* ret = T_.voidTy();
    if (l->bodyExpr) {
        if (retHint) {
            checkCoerce(l->bodyExpr, retHint, "lambda body");
            ret = retHint;
        } else {
            ret = check(l->bodyExpr, nullptr);
            if (ret->kind == TypeKind::Null) {
                err(DiagID::TYPE_CannotInfer, l->bodyExpr->location(), "cannot infer the return type from 'null'; annotate the lambda's result");
                ret = T_.errorTy();
            }
        }
    } else if (l->bodyBlock) {
        checkBlock(l->bodyBlock, false, retHint);
        if (l->bodyBlock->trailingExpr && l->bodyBlock->trailingExpr->sem.type &&
            !l->bodyBlock->trailingExpr->sem.type->isVoid()) {
            const Type* tt = l->bodyBlock->trailingExpr->sem.type;
            if (retHint) { checkCoerce(l->bodyBlock->trailingExpr, retHint, "lambda result"); ret = retHint; }
            else if (lctx.returnType && !lctx.returnType->isVoid()) { checkCoerce(l->bodyBlock->trailingExpr, lctx.returnType, "lambda result"); ret = lctx.returnType; }
            else ret = tt;
        } else {
            ret = lctx.returnType ? lctx.returnType : (retHint ? retHint : T_.voidTy());
            if (!ret->isVoid() && !ret->isNever() && !blockAlwaysReturns(l->bodyBlock))
                err(DiagID::TYPE_MissingReturn, e->location(), "this lambda must return a value of type " + ret->toString() + " on every path");
        }
    }
    // a borrowing closure handed back as the lambda's value would outlive the lambda's own variables
    auto escapes = [&](ExprNode* v) {
        if (!v) return;
        if (Entity* bad = escapingBorrow(v, lctx.id))
            err(DiagID::BORROW_ReturnLocalRef, v->location(),
                "this closure borrows the variable '" + std::string(bad->name) +
                "' of the enclosing lambda and cannot be returned from it; capture it with 'copy' or 'move' (RULE L4)");
    };
    escapes(l->bodyExpr);
    if (l->bodyBlock) escapes(l->bodyBlock->trailingExpr);
    popScope();
    fn_ = saved;

    info.fnType = T_.fnType(std::move(ptypes), ret);
    // a closure that captures nothing is a plain function pointer (RULE L8): no environment at all
    return info.fnType;
}

// Does `e` evaluate to a closure that borrows a local variable of the current function?
Entity* Checker::escapingBorrow(ExprNode* e, uint32_t fnId) {
    while (e && e->is(ASTNodeKind::CoerceExpr)) e = e->as<CoerceExpr>()->inner;
    if (!e || !e->is(ASTNodeKind::LambdaExpr)) return nullptr;
    auto it = prog_.lambdas.find(e);
    if (it == prog_.lambdas.end() || it->second.mode != 0) return nullptr;
    for (Entity* c : it->second.captures) {
        // variables of the function being left die with its frame
        if ((c->kind == EntityKind::Local || c->kind == EntityKind::Param) && c->fnId == fnId) return c;
    }
    return nullptr;
}

} // namespace vex::sema
