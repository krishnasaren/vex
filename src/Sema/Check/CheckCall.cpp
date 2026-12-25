// src/Sema/Check/CheckCall.cpp — calls, member access, indexing, conversions.
#include "vex/Sema/Checker.h"

#include <algorithm>

namespace vex::sema {

// Strips borrows and owning pointers: `p.x` works on Point, &Point, ^Point, ~Point.
static const Type* autoDeref(const Type* t) {
    while (t && (t->kind == TypeKind::Ref || t->kind == TypeKind::Owned || t->kind == TypeKind::Shared))
        t = t->elem;
    return t;
}

// ── argument normalisation ────────────────────────────────────────────────────
//
// After this runs, c->args holds exactly one entry per declared parameter, in
// declaration order: provided arguments (coerced to the parameter type), default
// values, or a packed list for a variadic parameter.  Code generation never has to
// reason about names, defaults or variadics again.

bool Checker::normalizeArgs(CallExpr* c, const std::vector<ParamView>& ps, std::string_view calleeName,
                            SourceLocation loc) {
    const size_t n = ps.size();
    std::vector<ExprNode*> slot(n, nullptr);
    std::vector<ExprNode*> variadicArgs;
    bool spreadGiven = false;
    bool ok = true;
    const bool hasVariadic = n > 0 && ps.back().isVariadic;
    size_t next = 0;
    bool sawNamed = false;

    for (auto& a : c->args) {
        if (a.isSpread) {
            if (!hasVariadic) { err(DiagID::TYPE_WrongArgCount, a.loc, "spread argument needs a variadic parameter"); ok = false; continue; }
            slot[n - 1] = a.value;
            spreadGiven = true;
            continue;
        }
        if (!a.name.empty()) {
            sawNamed = true;
            size_t idx = n;
            for (size_t i = 0; i < n; ++i) if (ps[i].name == a.name) idx = i;
            if (idx == n) {
                err(DiagID::TYPE_UnknownMember, a.loc, "'" + std::string(calleeName) + "' has no parameter named '" + std::string(a.name) + "'");
                ok = false; continue;
            }
            if (slot[idx]) { err(DiagID::TYPE_Mismatch, a.loc, "parameter '" + std::string(a.name) + "' is given twice"); ok = false; continue; }
            slot[idx] = a.value;
            continue;
        }
        if (sawNamed) { err(DiagID::TYPE_Mismatch, a.loc, "positional arguments must come before named arguments (RULE F7)"); ok = false; }
        if (hasVariadic && next >= n - 1) { variadicArgs.push_back(a.value); continue; }
        if (next >= n) {
            err(DiagID::TYPE_WrongArgCount, a.loc, "too many arguments to '" + std::string(calleeName) + "': expected " + std::to_string(n));
            ok = false; continue;
        }
        slot[next++] = a.value;
    }

    std::vector<CallArg> out;
    for (size_t i = 0; i < n; ++i) {
        CallArg ca;
        ca.name = ps[i].name;
        ca.loc = loc;
        ca.isSpread = false;
        if (ps[i].isVariadic) {
            const Type* listTy = ps[i].type;                 // []T
            if (spreadGiven) {
                checkCoerce(slot[i], listTy, "spread argument");
                ca.value = slot[i];
            } else {
                auto* l = ast_.make<ListExpr>(loc);
                for (auto* v : variadicArgs) {
                    ExprNode* vv = v;
                    checkCoerce(vv, listTy->elem, "variadic argument");
                    l->elements.push_back(vv);
                }
                l->sem.type = listTy;
                ca.value = l;
            }
        } else if (slot[i]) {
            checkCoerce(slot[i], ps[i].type, "argument '" + std::string(ps[i].name) + "'");
            ca.value = slot[i];
        } else if (ps[i].defaultValue) {
            ca.value = ps[i].defaultValue;                   // evaluated at the call site (RULE F6)
        } else {
            err(DiagID::TYPE_WrongArgCount, loc, "missing argument '" + std::string(ps[i].name) + "' in call to '" + std::string(calleeName) + "'");
            ok = false;
            continue;
        }
        out.push_back(ca);
    }
    if (ok) c->args = std::move(out);
    return ok;
}

// The parameters of a function entity, without the receiver.
std::vector<ParamView> Checker::paramsOf(Entity* fn) {
    std::vector<ParamView> v;
    std::vector<Param*>* decls = nullptr;
    if (fn->decl) {
        if (fn->decl->is(ASTNodeKind::InitDecl)) decls = &fn->decl->as<InitDecl>()->params;
        else if (fn->fn) decls = &fn->fn->params;
    }
    const Type* ft = fn->type;
    size_t ti = (fn->selfMode != 0) ? 1 : 0;
    if (decls) {
        for (auto* p : *decls) {
            if (p->isSelf) continue;
            ParamView pv;
            pv.name = p->name;
            pv.type = ti < ft->elems.size() ? ft->elems[ti] : T_.errorTy();
            pv.defaultValue = p->defaultValue;
            pv.isVariadic = p->isVariadic;
            ++ti;
            v.push_back(pv);
        }
    } else {
        for (; ti < ft->elems.size(); ++ti) { ParamView pv; pv.type = ft->elems[ti]; v.push_back(pv); }
    }
    return v;
}

// ── calls ─────────────────────────────────────────────────────────────────────

const Type* Checker::finishDirect(ExprNode*& e, CallExpr* c, Entity* fn, Res kind, SourceLocation loc) {
    if (fn->isGeneric) { unsupported(loc, "calling generic function '" + std::string(fn->name) + "'"); return T_.errorTy(); }
    if (!fn->type) return T_.errorTy();
    auto ps = paramsOf(fn);
    normalizeArgs(c, ps, fn->name, loc);
    e->sem.entity = fn;
    e->sem.kind = (uint8_t)kind;
    if (fn->isExtern && !fn->fn->isExtern) {}
    return fn->type->ret ? fn->type->ret : T_.voidTy();
}

// Is `arg` plausible for parameter type `pt`? (used to choose between `init` overloads)
bool Checker::argFits(ExprNode* arg, const Type* pt) {
    if (arg->is(ASTNodeKind::IntLitExpr)) return pt->isInt() || (pt->isOptional() && pt->elem->isInt());
    if (arg->is(ASTNodeKind::FloatLitExpr)) return pt->isFloat() || (pt->isOptional() && pt->elem->isFloat());
    ExprNode* tmp = arg;
    const Type* t = tmp->sem.type;
    if (!t) {
        // arguments are checked lazily once; do it without hints to learn the type
        t = check(tmp, nullptr);
    }
    return isImplicitlyConvertible(t, pt);
}

const Type* Checker::checkCtorCall(ExprNode*& e, CallExpr* c, AggInfo* a, SourceLocation loc) {
    resolveAgg(a);
    if (a->type->isClass()) { unsupported(loc, "class construction"); return T_.errorTy(); }
    if (!a->type->isStruct()) {
        err(DiagID::TYPE_NotCallable, loc, "'" + std::string(a->name) + "' is not a struct and cannot be constructed");
        return T_.errorTy();
    }
    if (!a->inits.empty()) {
        // pick the init whose parameters fit the arguments
        Entity* chosen = nullptr;
        int matches = 0;
        for (auto* in : a->inits) {
            auto ps = paramsOf(in);
            size_t required = 0;
            for (auto& p : ps) if (!p.defaultValue && !p.isVariadic) ++required;
            size_t positional = 0;
            bool named = false;
            for (auto& arg : c->args) { if (arg.name.empty()) ++positional; else named = true; }
            if (c->args.size() < required || c->args.size() > ps.size()) continue;
            bool fits = true;
            if (!named)
                for (size_t i = 0; i < positional && i < ps.size(); ++i)
                    if (!argFits(c->args[i].value, ps[i].type)) { fits = false; break; }
            if (fits) { chosen = in; ++matches; }
        }
        if (matches == 0) {
            err(DiagID::TYPE_NoMatchingOverload, loc, "no 'init' of '" + std::string(a->name) + "' matches these arguments");
            return T_.errorTy();
        }
        if (matches > 1)
            err(DiagID::TYPE_AmbiguousOverload, loc, "call to 'init' of '" + std::string(a->name) + "' is ambiguous");
        auto ps = paramsOf(chosen);
        normalizeArgs(c, ps, a->name, loc);
        e->sem.entity = chosen;
        e->sem.kind = (uint8_t)Res::CallInit;
        return a->type;
    }
    // no `init`: positional memberwise construction, Point(3.0, 4.0)
    std::vector<ParamView> ps;
    for (auto& f : a->fields) {
        ParamView pv; pv.name = f.name; pv.type = f.type; pv.defaultValue = f.defaultValue;
        ps.push_back(pv);
    }
    normalizeArgs(c, ps, a->name, loc);
    e->sem.kind = (uint8_t)Res::CallMemberwise;
    return a->type;
}

const Type* Checker::checkVariantCall(ExprNode*& e, CallExpr* c, AggInfo* a, const VariantInfo* v, SourceLocation loc) {
    std::vector<ParamView> ps;
    for (size_t i = 0; i < v->payload.size(); ++i) {
        ParamView pv;
        pv.name = i < v->payloadNames.size() ? v->payloadNames[i] : std::string_view{};
        pv.type = v->payload[i];
        ps.push_back(pv);
    }
    if (v->payload.empty()) {
        err(DiagID::TYPE_NotCallable, loc, "variant '" + std::string(v->name) + "' has no payload; write it without parentheses");
        return a->type;
    }
    normalizeArgs(c, ps, v->name, loc);
    e->sem.kind = (uint8_t)Res::CallVariant;
    e->sem.index = v->index;
    return a->type;
}

const Type* Checker::checkConversionCall(ExprNode*& e, CallExpr* c, const Type* target) {
    if (c->args.size() != 1 || !c->args[0].name.empty()) {
        err(DiagID::TYPE_WrongArgCount, e->location(), target->toString() + "(...) takes exactly one argument");
        return target;
    }
    const Type* from = check(c->args[0].value, nullptr);
    if (from->isError()) return target;
    bool numeric = (from->isNumeric() || from->kind == TypeKind::Char || from->isBool()) &&
                   (target->isNumeric() || target->kind == TypeKind::Char);
    const bool toStr = target->isStr() && (from->isNumeric() || from->isBool() || from->kind == TypeKind::Char || from->isStr());
    const bool fromStr = from->isStr() && target->isNumeric() && !(target->isInt() && target->bits > 64);
    if (!(numeric || from == target || toStr || fromStr)) {
        err(DiagID::TYPE_Mismatch, e->location(), "cannot convert " + from->toString() + " to " + target->toString());
        return target;
    }
    e->sem.kind = (uint8_t)Res::CallConvert;
    return target;
}

const Type* Checker::checkIndirectCall(ExprNode*& e, CallExpr* c, const Type* ft, SourceLocation loc) {
    if (!ft->isFn()) {
        err(DiagID::TYPE_NotCallable, loc, "value of type " + ft->toString() + " is not callable");
        return T_.errorTy();
    }
    std::vector<ParamView> ps;
    for (auto* p : ft->elems) { ParamView pv; pv.type = p; ps.push_back(pv); }
    for (auto& a : c->args)
        if (!a.name.empty() || a.isSpread) { err(DiagID::TYPE_Mismatch, a.loc, "named and spread arguments need a declared function"); return ft->ret; }
    normalizeArgs(c, ps, "function value", loc);
    e->sem.kind = (uint8_t)Res::CallIndirect;
    return ft->ret ? ft->ret : T_.voidTy();
}

const Type* Checker::checkCall(ExprNode*& e, CallExpr* c, const Type* expected) {
    const SourceLocation loc = e->location();

    ExprNode* callee = c->callee;

    // int?("12") — checked conversion that yields an optional
    if (callee->is(ASTNodeKind::ErrorPropExpr)) {
        ExprNode* inner = callee->as<ErrorPropExpr>()->inner;
        if (inner->is(ASTNodeKind::IdentExpr) && !lookup(inner->as<IdentExpr>()->name)) {
            const Type* target = primitiveByName(inner->as<IdentExpr>()->name);
            if (target && target->isNumeric()) {
                if (c->args.size() != 1) { err(DiagID::TYPE_WrongArgCount, loc, target->toString() + "?(...) takes exactly one argument"); return T_.errorTy(); }
                const Type* from = check(c->args[0].value, nullptr);
                if (!from->isError() && !(from->isStr() || from->isNumeric())) {
                    err(DiagID::TYPE_Mismatch, loc, "cannot convert " + from->toString() + " to " + target->toString());
                    return T_.errorTy();
                }
                e->sem.kind = (uint8_t)Res::CallConvert;
                e->sem.index = 1;                       // checked: result is T?
                return T_.optionalOf(target);
            }
        }
    }

    // ── name(...) ─────────────────────────────────────────────────────────────
    if (callee->is(ASTNodeKind::IdentExpr)) {
        auto name = callee->as<IdentExpr>()->name;
        Entity* en = lookup(name);
        if (!en) {
            if (const Type* bt = checkBuiltinFn(e, c, name)) return bt;
            if (name == "Ok" || name == "Err") {
                if (Entity* re = resultEntity()) {
                    const Type* inst = inferGenericEnum(re, name, c, expected, loc);
                    if (inst->isError()) { for (auto& a : c->args) check(a.value, nullptr); return inst; }
                    AggInfo* ia = aggOf(inst);
                    return checkVariantCall(e, c, ia, ia->variant(name), loc);
                }
            }
            if (auto* p = primitiveByName(name); p && !p->isVoid() && !p->isNever()) return checkConversionCall(e, c, p);
            err(DiagID::SEMA_UndefinedName, callee->location(), "use of undeclared identifier '" + std::string(name) + "'");
            for (auto& a : c->args) check(a.value, nullptr);
            return T_.errorTy();
        }
        callee->sem.entity = en;
        switch (en->kind) {
        case EntityKind::Fn:
            if (en->isGeneric) return checkGenericCall(e, c, en, expected);
            if (!c->typeArgs.empty()) { err(DiagID::TYPE_Mismatch, loc, "'" + std::string(name) + "' is not generic"); return T_.errorTy(); }
            callee->sem.kind = (uint8_t)Res::FnRef;
            callee->sem.type = en->type;
            return finishDirect(e, c, en, Res::CallDirect, loc);
        case EntityKind::Type: {
            if (en->isGeneric) {
                if (c->typeArgs.empty()) { unsupported(loc, "construction of generic type '" + std::string(name) + "' without type arguments"); return T_.errorTy(); }
                std::vector<const Type*> targs;
                for (auto* ta : c->typeArgs) targs.push_back(resolveType(ta));
                const Type* inst = instantiateAgg(en, targs, loc);
                AggInfo* ia = aggOf(inst);
                if (!ia) return T_.errorTy();
                callee->sem.kind = (uint8_t)Res::TypeName;
                callee->sem.type = inst;
                return checkCtorCall(e, c, ia, loc);
            }
            const Type* t = typeOfEntity(en);
            callee->sem.kind = (uint8_t)Res::TypeName;
            callee->sem.type = t;
            if (!en->agg) {
                // alias of a primitive: Meters(5) style conversion
                if (t && !t->isNominal()) return checkConversionCall(e, c, t);
                return T_.errorTy();
            }
            return checkCtorCall(e, c, en->agg, loc);
        }
        case EntityKind::Local: case EntityKind::Param: case EntityKind::Global: case EntityKind::Const: {
            if (en->kind == EntityKind::Local || en->kind == EntityKind::Param) noteCapture(en);
            const Type* ft = en->kind == EntityKind::Global || en->kind == EntityKind::Const ? (ensureGlobal(en), en->type) : en->type;
            callee->sem.kind = (uint8_t)(en->kind == EntityKind::Global ? Res::Global : Res::Local);
            callee->sem.type = ft;
            return checkIndirectCall(e, c, ft ? ft : T_.errorTy(), loc);
        }
        default:
            err(DiagID::TYPE_NotCallable, callee->location(), "'" + std::string(name) + "' is not callable");
            return T_.errorTy();
        }
    }

    // ── base.name(...) ────────────────────────────────────────────────────────
    if (callee->is(ASTNodeKind::MemberExpr)) {
        auto* m = callee->as<MemberExpr>();

        // module.func(...) / module.Type(...) / Type.static(...) / Enum.Variant(...)
        if (m->base->is(ASTNodeKind::IdentExpr)) {
            auto bname = m->base->as<IdentExpr>()->name;
            Entity* be = lookup(bname);
            if (be && be->kind == EntityKind::Module) {
                m->base->sem.entity = be;
                m->base->sem.kind = (uint8_t)Res::ModuleName;
                auto& ns = modInfo_[be->module].scope.names;
                auto it = ns.find(m->member);
                if (it == ns.end()) {
                    err(DiagID::SEMA_UndefinedName, callee->location(), "module '" + std::string(bname) + "' has no member '" + std::string(m->member) + "'");
                    for (auto& a : c->args) check(a.value, nullptr);
                    return T_.errorTy();
                }
                Entity* me = it->second;
                callee->sem.entity = me;
                if (me->kind == EntityKind::Fn) {
                    if (me->isGeneric) return checkGenericCall(e, c, me, expected);
                    callee->sem.kind = (uint8_t)Res::FnRef;
                    callee->sem.type = me->type;
                    return finishDirect(e, c, me, Res::CallDirect, loc);
                }
                if (me->kind == EntityKind::Type && me->agg && !me->isGeneric) {
                    callee->sem.kind = (uint8_t)Res::TypeName;
                    return checkCtorCall(e, c, me->agg, loc);
                }
                if ((me->kind == EntityKind::Global || me->kind == EntityKind::Const)) {
                    ensureGlobal(me);
                    return checkIndirectCall(e, c, me->type ? me->type : T_.errorTy(), loc);
                }
                err(DiagID::TYPE_NotCallable, callee->location(), "'" + std::string(m->member) + "' is not callable");
                return T_.errorTy();
            }
            if (bname == "Self" && curSelf_ && !be) be = aggOf(curSelf_) ? aggOf(curSelf_)->typeEntity : nullptr;
            if (be && be->kind == EntityKind::Type && be->isGeneric && be->decl && be->decl->is(ASTNodeKind::EnumDecl)) {
                const Type* inst = inferGenericEnum(be, m->member, c, expected, loc);
                if (inst->isError()) { for (auto& arg : c->args) check(arg.value, nullptr); return inst; }
                AggInfo* ia = aggOf(inst);
                const VariantInfo* v = ia ? ia->variant(m->member) : nullptr;
                if (!v) return T_.errorTy();
                m->base->sem.entity = be;
                m->base->sem.kind = (uint8_t)Res::TypeName;
                m->base->sem.type = inst;
                return checkVariantCall(e, c, ia, v, loc);
            }
            if (be && be->kind == EntityKind::Type && be->agg) {
                AggInfo* a = be->agg;
                resolveAgg(a);
                m->base->sem.entity = be;
                m->base->sem.kind = (uint8_t)Res::TypeName;
                m->base->sem.type = a->type;
                if (a->type->isEnum()) {
                    if (const VariantInfo* v = a->variant(m->member)) return checkVariantCall(e, c, a, v, loc);
                }
                auto mit = a->methods.find(m->member);
                if (mit == a->methods.end()) {
                    err(DiagID::TYPE_UnknownMember, callee->location(), "type '" + std::string(a->name) + "' has no static function '" + std::string(m->member) + "'");
                    for (auto& arg : c->args) check(arg.value, nullptr);
                    return T_.errorTy();
                }
                Entity* me = mit->second;
                if (!me->isStatic) {
                    err(DiagID::TYPE_InstanceOnType, callee->location(), "'" + std::string(m->member) + "' is an instance method; call it on a value, not on the type");
                    return T_.errorTy();
                }
                callee->sem.entity = me;
                callee->sem.kind = (uint8_t)Res::FnRef;
                return finishDirect(e, c, me, Res::CallStatic, loc);
            }
        }

        // value.method(...)
        const Type* bt = check(m->base, nullptr);
        if (bt->isError()) { for (auto& a : c->args) check(a.value, nullptr); return T_.errorTy(); }
        const Type* inner = autoDeref(bt);
        AggInfo* a = aggOf(inner);
        if (a) {
            resolveAgg(a);
            auto mit = a->methods.find(m->member);
            if (mit != a->methods.end()) {
                Entity* me = mit->second;
                if (me->isStatic) {
                    err(DiagID::TYPE_StaticOnInstance, callee->location(), "'" + std::string(m->member) + "' is a static function; call it as " + std::string(a->name) + "." + std::string(m->member) + "(...)");
                    return T_.errorTy();
                }
                if (me->selfMode == 3) {
                    // needs a mutable place (or an existing &mut reference)
                    if (!(bt->isRef() && bt->isMutRef) && !requireMutablePlace(m->base, "call a '&mut self' method on"))
                        return T_.errorTy();
                }
                callee->sem.entity = me;
                callee->sem.kind = (uint8_t)Res::FnRef;
                callee->sem.type = me->type;
                return finishDirect(e, c, me, Res::CallMethod, loc);
            }
            // a field holding a function value
            if (const FieldInfo* f = a->field(m->member); f && f->type->isFn()) {
                callee->sem.kind = (uint8_t)Res::Field;
                callee->sem.index = f->index;
                callee->sem.type = f->type;
                return checkIndirectCall(e, c, f->type, loc);
            }
            { BuiltinSig probe; if (builtinSig(inner, m->member, probe)) return checkBuiltinMethod(e, c, m, bt, inner); }
            err(DiagID::TYPE_UnknownMember, callee->location(), "type '" + inner->toString() + "' has no method '" + std::string(m->member) + "'");
            for (auto& arg : c->args) check(arg.value, nullptr);
            return T_.errorTy();
        }
        return checkBuiltinMethod(e, c, m, bt, inner);
    }

    // ── (expr)(...) ───────────────────────────────────────────────────────────
    const Type* ct = check(c->callee, nullptr);
    if (ct->isError()) { for (auto& a : c->args) check(a.value, nullptr); return T_.errorTy(); }
    return checkIndirectCall(e, c, ct, loc);
}

// ── member access ─────────────────────────────────────────────────────────────

const Type* Checker::checkMember(ExprNode*& e, MemberExpr* m, const Type* expected) {
    (void)expected;
    // module.name / Type.Variant / Type.staticFn
    if (m->base->is(ASTNodeKind::IdentExpr)) {
        auto bname = m->base->as<IdentExpr>()->name;
        Entity* be = lookup(bname);
        if (!be && bname == "Self" && curSelf_ && aggOf(curSelf_)) be = aggOf(curSelf_)->typeEntity;
        if (be && be->kind == EntityKind::Module) {
            m->base->sem.entity = be;
            m->base->sem.kind = (uint8_t)Res::ModuleName;
            auto& ns = modInfo_[be->module].scope.names;
            auto it = ns.find(m->member);
            if (it == ns.end()) {
                err(DiagID::SEMA_UndefinedName, e->location(), "module '" + std::string(bname) + "' has no member '" + std::string(m->member) + "'");
                return T_.errorTy();
            }
            Entity* me = it->second;
            e->sem.entity = me;
            switch (me->kind) {
            case EntityKind::Fn:     e->sem.kind = (uint8_t)Res::FnRef; return me->type ? me->type : T_.errorTy();
            case EntityKind::Global: ensureGlobal(me); e->sem.kind = (uint8_t)Res::Global; return me->type ? me->type : T_.errorTy();
            case EntityKind::Const:  ensureGlobal(me); e->sem.kind = (uint8_t)Res::ConstVal; return me->type ? me->type : T_.errorTy();
            case EntityKind::Type:   e->sem.kind = (uint8_t)Res::TypeName; return typeOfEntity(me) ? typeOfEntity(me) : T_.errorTy();
            default:                 e->sem.kind = (uint8_t)Res::ModuleName; return T_.voidTy();
            }
        }
        if (be && be->kind == EntityKind::Type && be->isGeneric && be->decl && be->decl->is(ASTNodeKind::EnumDecl)) {
            const Type* inst = inferGenericEnum(be, m->member, nullptr, expected, e->location());
            if (inst->isError()) return inst;
            AggInfo* ia = aggOf(inst);
            const VariantInfo* v = ia ? ia->variant(m->member) : nullptr;
            if (!v) return T_.errorTy();
            m->base->sem.entity = be;
            m->base->sem.kind = (uint8_t)Res::TypeName;
            m->base->sem.type = inst;
            if (!v->payload.empty()) {
                err(DiagID::TYPE_WrongArgCount, e->location(), "variant '" + std::string(v->name) + "' needs " + std::to_string(v->payload.size()) + " argument(s)");
                return inst;
            }
            e->sem.kind = (uint8_t)Res::UnitVariant;
            e->sem.index = v->index;
            return inst;
        }
        if (be && be->kind == EntityKind::Type && be->agg) {
            AggInfo* a = be->agg;
            resolveAgg(a);
            m->base->sem.entity = be;
            m->base->sem.kind = (uint8_t)Res::TypeName;
            m->base->sem.type = a->type;
            if (a->type->isEnum())
                if (const VariantInfo* v = a->variant(m->member)) {
                    if (!v->payload.empty()) {
                        err(DiagID::TYPE_WrongArgCount, e->location(), "variant '" + std::string(v->name) + "' needs " + std::to_string(v->payload.size()) + " argument(s)");
                        return a->type;
                    }
                    e->sem.kind = (uint8_t)Res::UnitVariant;
                    e->sem.index = v->index;
                    return a->type;
                }
            auto mit = a->methods.find(m->member);
            if (mit != a->methods.end() && mit->second->isStatic) {
                e->sem.entity = mit->second;
                e->sem.kind = (uint8_t)Res::FnRef;
                return mit->second->type;
            }
            err(DiagID::TYPE_UnknownMember, e->location(), "type '" + std::string(a->name) + "' has no member '" + std::string(m->member) + "'");
            return T_.errorTy();
        }
    }

    const Type* bt = check(m->base, nullptr);
    if (bt->isError()) return bt;
    const Type* inner = autoDeref(bt);

    if (inner->kind == TypeKind::Tuple) {
        char* end = nullptr;
        unsigned long idx = std::strtoul(std::string(m->member).c_str(), &end, 10);
        if (end && *end == '\0' && !m->member.empty() && idx < inner->elems.size()) {
            e->sem.kind = (uint8_t)Res::TupleField;
            e->sem.index = static_cast<uint32_t>(idx);
            return inner->elems[idx];
        }
        err(DiagID::TYPE_UnknownMember, e->location(), "tuple " + inner->toString() + " has no field '" + std::string(m->member) + "'");
        return T_.errorTy();
    }

    if (AggInfo* a = aggOf(inner)) {
        resolveAgg(a);
        if (const FieldInfo* f = a->field(m->member)) {
            e->sem.kind = (uint8_t)Res::Field;
            e->sem.index = f->index;
            return f->type;
        }
        auto mit = a->methods.find(m->member);
        if (mit != a->methods.end()) {
            err(DiagID::TYPE_Mismatch, e->location(), "method '" + std::string(m->member) + "' must be called; method values are not supported");
            return T_.errorTy();
        }
        err(DiagID::TYPE_UnknownMember, e->location(), "type '" + std::string(a->name) + "' has no field '" + std::string(m->member) + "'");
        return T_.errorTy();
    }

    err(DiagID::TYPE_UnknownMember, e->location(), "type '" + inner->toString() + "' has no member '" + std::string(m->member) + "'");
    return T_.errorTy();
}

// ── indexing ──────────────────────────────────────────────────────────────────

const Type* Checker::checkIndex(ExprNode*& e, IndexExpr* ix) {
    const Type* bt = check(ix->base, nullptr);
    if (ix->index->is(ASTNodeKind::RangeExpr)) {
        unsupported(e->location(), "slicing with a range");
        return T_.errorTy();
    }
    const Type* it = check(ix->index, nullptr);
    if (bt->isError() || it->isError()) return T_.errorTy();
    const Type* base = autoDeref(bt);
    if (base->kind == TypeKind::Map) {
        checkCoerce(ix->index, base->key, "map key");
        return base->elem;
    }
    if (!it->isInt()) {
        err(DiagID::TYPE_Mismatch, ix->index->location(), "index must be an integer, found " + it->toString());
        return T_.errorTy();
    }
    switch (base->kind) {
    case TypeKind::Array: case TypeKind::List: case TypeKind::Slice: case TypeKind::Ptr:
        return base->elem;
    case TypeKind::Str:
        return T_.u8Ty();
    default:
        err(DiagID::TYPE_Mismatch, e->location(), "cannot index a value of type " + bt->toString());
        return T_.errorTy();
    }
}

} // namespace vex::sema
