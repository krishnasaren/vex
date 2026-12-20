// src/Sema/Check/CheckErr.cpp — Result, optionals and the operators around them
// (`?`, `??`, `?.`), plus the free functions panic and assert.
#include "vex/Sema/Checker.h"

namespace vex::sema {

Entity* Checker::resultEntity() {
    Entity* e = lookup("Result");
    if (e && e->kind == EntityKind::Type && e->isGeneric && e->decl && e->decl->is(ASTNodeKind::EnumDecl)) return e;
    return nullptr;
}

bool Checker::isResultType(const Type* t) {
    if (!t || !t->isEnum() || !t->templateDecl) return false;
    Entity* r = resultEntity();
    return r && r->decl == t->templateDecl;
}

// ── panic / assert ────────────────────────────────────────────────────────────

const Type* Checker::checkBuiltinFn(ExprNode*& e, CallExpr* c, std::string_view name) {
    const SourceLocation loc = e->location();
    if (name == "panic") {
        std::vector<ParamView> ps;
        ParamView m; m.name = "message"; m.type = T_.strTy(); ps.push_back(m);
        normalizeArgs(c, ps, name, loc);
        e->sem.kind = (uint8_t)Res::CallBuiltin;
        e->sem.index = (uint32_t)Bi::Panic;
        return T_.neverTy();
    }
    if (name == "assert") {
        std::vector<ParamView> ps;
        ParamView cond; cond.name = "condition"; cond.type = T_.boolTy(); ps.push_back(cond);
        ParamView msg; msg.name = "message"; msg.type = T_.strTy();
        auto* dflt = ast_.make<StringLitExpr>(loc, "assertion failed");
        dflt->sem.type = T_.strTy();
        msg.defaultValue = dflt;
        ps.push_back(msg);
        normalizeArgs(c, ps, name, loc);
        e->sem.kind = (uint8_t)Res::CallBuiltin;
        e->sem.index = (uint32_t)Bi::Assert;
        return T_.voidTy();
    }
    return nullptr;
}

// ── expr? ─────────────────────────────────────────────────────────────────────

const Type* Checker::checkErrorProp(ExprNode*& e, ErrorPropExpr* ep) {
    const Type* ot = check(ep->inner, nullptr);
    if (ot->isError()) return ot;
    const Type* rt = fn_ && fn_->returnType ? fn_->returnType : T_.voidTy();
    if (!fn_ || !fn_->fn) {
        err(DiagID::TYPE_Mismatch, e->location(), "'?' is not valid outside a function");
        return T_.errorTy();
    }

    if (isResultType(ot)) {
        if (!isResultType(rt)) {
            err(DiagID::TYPE_Mismatch, e->location(),
                "'?' on a Result needs the enclosing function to return a Result, but it returns " + rt->toString());
            return ot->args[0];
        }
        if (rt->args[1] != ot->args[1]) {
            err(DiagID::TYPE_Mismatch, e->location(),
                "'?' cannot convert the error type " + ot->args[1]->toString() + " into " + rt->args[1]->toString() +
                "; the function must declare the same error type (From conversions are not implemented yet)");
        }
        e->sem.kind = (uint8_t)Res::PropResult;
        return ot->args[0];
    }
    if (ot->isOptional()) {
        if (!rt->isOptional()) {
            err(DiagID::TYPE_NullableRequired, e->location(),
                "'?' on an optional needs the enclosing function to return an optional type, but it returns " + rt->toString());
            return ot->elem;
        }
        e->sem.kind = (uint8_t)Res::PropOptional;
        return ot->elem;
    }
    err(DiagID::TYPE_Mismatch, e->location(), "the '?' operator needs a Result or an optional value, found " + ot->toString());
    return T_.errorTy();
}

// ── a ?? b ────────────────────────────────────────────────────────────────────

const Type* Checker::checkNullCoalesce(ExprNode*& e, NullCoalesceExpr* nc, const Type* expected) {
    const Type* lt = check(nc->left, expected ? T_.optionalOf(expected) : nullptr);
    if (lt->isError()) { check(nc->right, nullptr); return lt; }
    if (!lt->isOptional()) {
        err(DiagID::TYPE_NullableRequired, e->location(), "the left side of '??' must be an optional value, found " + lt->toString());
        check(nc->right, nullptr);
        return lt;
    }
    const Type* rt = check(nc->right, lt);
    if (rt->isError()) return lt->elem;
    if (rt == lt) return lt;                                 // a ?? b ?? c  stays optional until the last default
    checkCoerce(nc->right, lt->elem, "right side of '??'");
    return lt->elem;
}

// ── a?.b  /  a?.f(...) ────────────────────────────────────────────────────────

const Type* Checker::checkSafeCall(ExprNode*& e, SafeCallExpr* sc) {
    const Type* bt = check(sc->base, nullptr);
    if (bt->isError()) return bt;
    if (!bt->isOptional()) {
        err(DiagID::TYPE_NullableRequired, e->location(), "'?.' needs an optional value on its left, found " + bt->toString());
        return T_.errorTy();
    }
    const Type* inner = bt->elem;
    while (inner && (inner->kind == TypeKind::Ref || inner->kind == TypeKind::Owned || inner->kind == TypeKind::Shared)) inner = inner->elem;
    AggInfo* a = aggOf(inner);
    if (!a) { unsupported(e->location(), "'?.' on a value of type " + bt->toString()); return T_.errorTy(); }
    resolveAgg(a);

    if (!sc->isCall) {
        const FieldInfo* f = a->field(sc->member);
        if (!f) { err(DiagID::TYPE_UnknownMember, e->location(), "type '" + std::string(a->name) + "' has no field '" + std::string(sc->member) + "'"); return T_.errorTy(); }
        e->sem.index = f->index;
        return T_.optionalOf(f->type);
    }
    auto mit = a->methods.find(sc->member);
    if (mit == a->methods.end() || mit->second->isStatic) {
        err(DiagID::TYPE_UnknownMember, e->location(), "type '" + std::string(a->name) + "' has no method '" + std::string(sc->member) + "'");
        return T_.errorTy();
    }
    Entity* me = mit->second;
    if (me->selfMode == 1 && needsDrop(inner)) { unsupported(e->location(), "'?.' calling a method that consumes self"); return T_.errorTy(); }
    CallExpr tmp(e->location(), nullptr);
    tmp.args = sc->args;
    auto ps = paramsOf(me);
    if (!normalizeArgs(&tmp, ps, sc->member, e->location())) return T_.errorTy();
    sc->args = tmp.args;
    e->sem.entity = me;
    const Type* r = me->type->ret ? me->type->ret : T_.voidTy();
    return r->isVoid() ? r : T_.optionalOf(r);
}

} // namespace vex::sema
