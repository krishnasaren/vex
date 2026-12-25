// src/Sema/Check/CheckGeneric.cpp — generics by monomorphisation (RULES G10, G13, G14).
//
// A generic declaration is kept as a template.  Every distinct set of type arguments produces
// a fresh declaration, re-parsed from the template's tokens, whose type parameters are bound to
// the concrete types; that declaration is then checked and compiled like any other.
#include "vex/Sema/Checker.h"

#include "vex/Parser/Parser.h"

#include <algorithm>

namespace vex::sema {

// ── type patterns ─────────────────────────────────────────────────────────────

bool Checker::containsParam(const Type* t) const {
    if (!t) return false;
    switch (t->kind) {
    case TypeKind::Param: return true;
    case TypeKind::Ptr: case TypeKind::Ref: case TypeKind::Owned: case TypeKind::Shared:
    case TypeKind::Optional: case TypeKind::Array: case TypeKind::Slice: case TypeKind::List: case TypeKind::Set:
        return containsParam(t->elem);
    case TypeKind::Map: return containsParam(t->key) || containsParam(t->elem);
    case TypeKind::Tuple:
        for (auto* e : t->elems) if (containsParam(e)) return true;
        return false;
    case TypeKind::Fn:
        for (auto* e : t->elems) if (containsParam(e)) return true;
        return containsParam(t->ret);
    case TypeKind::Struct: case TypeKind::Class: case TypeKind::Enum:
        for (auto* a : t->args) if (containsParam(a)) return true;
        return false;
    default: return false;
    }
}

bool Checker::unify(const Type* pat, const Type* act, std::vector<const Type*>& b) {
    if (!pat || !act) return true;
    if (!containsParam(pat)) return true;
    if (act->isError() || act->isNever() || act->kind == TypeKind::Null) return true;
    if (pat->kind == TypeKind::Param) {
        if (pat->paramIndex >= b.size()) return true;
        const Type*& slot = b[pat->paramIndex];
        if (!slot) { slot = act; return true; }
        return slot == act || isImplicitlyConvertible(act, slot);
    }
    // a value of type U unifies with T? by unifying with U's payload as well
    if (pat->kind == TypeKind::Optional && act->kind != TypeKind::Optional) return unify(pat->elem, act, b);
    if (pat->kind != act->kind) return false;
    switch (pat->kind) {
    case TypeKind::Ptr: case TypeKind::Ref: case TypeKind::Owned: case TypeKind::Shared:
    case TypeKind::Optional: case TypeKind::Slice: case TypeKind::List: case TypeKind::Set:
        return unify(pat->elem, act->elem, b);
    case TypeKind::Array: return pat->count == act->count && unify(pat->elem, act->elem, b);
    case TypeKind::Map: return unify(pat->key, act->key, b) && unify(pat->elem, act->elem, b);
    case TypeKind::Tuple: case TypeKind::Fn: {
        if (pat->elems.size() != act->elems.size()) return false;
        for (size_t i = 0; i < pat->elems.size(); ++i) if (!unify(pat->elems[i], act->elems[i], b)) return false;
        return pat->kind == TypeKind::Fn ? unify(pat->ret, act->ret, b) : true;
    }
    case TypeKind::Struct: case TypeKind::Class: case TypeKind::Enum: {
        if (!pat->templateDecl || pat->templateDecl != act->templateDecl || pat->args.size() != act->args.size()) return false;
        for (size_t i = 0; i < pat->args.size(); ++i) if (!unify(pat->args[i], act->args[i], b)) return false;
        return true;
    }
    default: return true;
    }
}

const Type* Checker::substitute(const Type* t, const std::vector<const Type*>& b) {
    if (!t || !containsParam(t)) return t;
    switch (t->kind) {
    case TypeKind::Param:
        return (t->paramIndex < b.size() && b[t->paramIndex]) ? b[t->paramIndex] : t;
    case TypeKind::Ptr:      return T_.ptrTo(substitute(t->elem, b));
    case TypeKind::Ref:      return T_.refTo(substitute(t->elem, b), t->isMutRef);
    case TypeKind::Owned:    return T_.ownedOf(substitute(t->elem, b));
    case TypeKind::Shared:   return T_.sharedOf(substitute(t->elem, b));
    case TypeKind::Optional: return T_.optionalOf(substitute(t->elem, b));
    case TypeKind::Array:    return T_.arrayOf(substitute(t->elem, b), t->count);
    case TypeKind::Slice:    return T_.sliceOf(substitute(t->elem, b));
    case TypeKind::List:     return T_.listOf(substitute(t->elem, b));
    case TypeKind::Set:      return T_.setOf(substitute(t->elem, b));
    case TypeKind::Map:      return T_.mapOf(substitute(t->key, b), substitute(t->elem, b));
    case TypeKind::Tuple: {
        std::vector<const Type*> el;
        for (auto* e : t->elems) el.push_back(substitute(e, b));
        return T_.tupleOf(std::move(el));
    }
    case TypeKind::Fn: {
        std::vector<const Type*> ps;
        for (auto* e : t->elems) ps.push_back(substitute(e, b));
        return T_.fnType(std::move(ps), substitute(t->ret, b), t->isVariadic);
    }
    case TypeKind::Struct: case TypeKind::Class: case TypeKind::Enum: {
        std::vector<const Type*> args;
        for (auto* a : t->args) args.push_back(substitute(a, b));
        // find the template entity again and instantiate
        for (auto* a : prog_.types_) {
            (void)a;
        }
        Entity* ge = nullptr;
        for (auto& e : prog_.entities)
            if (e.kind == EntityKind::Type && e.isGeneric && e.decl == t->templateDecl) { ge = &e; break; }
        if (!ge) return t;
        return instantiateAgg(ge, args, {});
    }
    default: return t;
    }
}

// ── scopes binding type parameters ────────────────────────────────────────────

Checker::Scope* Checker::newTypeScope(Scope* parent, const std::vector<std::string_view>& names,
                                      const std::vector<const Type*>& types) {
    scopes_.emplace_back();
    Scope* s = &scopes_.back();
    s->parent = parent;
    for (size_t i = 0; i < names.size() && i < types.size(); ++i) {
        Entity* e = prog_.newEntity(EntityKind::Type, names[i]);
        e->type = types[i];
        e->isResolved = true;
        s->names[names[i]] = e;
    }
    return s;
}

static std::vector<std::string_view> paramNames(GenericParamList* g) {
    std::vector<std::string_view> n;
    if (g) for (auto& p : g->params) n.push_back(p.name);
    return n;
}

static std::string argList(const std::vector<const Type*>& args) {
    std::string s = "<";
    for (size_t i = 0; i < args.size(); ++i) { if (i) s += ", "; s += args[i]->toString(); }
    return s + ">";
}

DeclNode* Checker::reparse(DeclNode* templ) {
    if (!templ || !templ->srcTokens) return nullptr;
    Parser sub(*templ->srcTokens, ast_, srcMgr_, diags_);
    return sub.reparseDeclaration();
}

// ── generic functions ─────────────────────────────────────────────────────────

Checker::GenericSig& Checker::genericSigOf(Entity* ge) {
    GenericSig& gs = genericSigs_[ge];
    if (gs.done) return gs;
    gs.done = true;
    gs.names = paramNames(ge->fn->generics);
    std::vector<const Type*> patterns;
    for (size_t i = 0; i < gs.names.size(); ++i) patterns.push_back(T_.param(gs.names[i], (uint32_t)i));

    ModuleDecl* savedMod = curModule_;
    Scope* savedScope = scope_;
    curModule_ = ge->module;
    scope_ = newTypeScope(&modInfo_[ge->module].scope, gs.names, patterns);
    for (auto* p : ge->fn->params) {
        if (p->isSelf) continue;
        const Type* pt = p->type ? resolveType(p->type) : T_.errorTy();
        if (p->isVariadic) pt = T_.listOf(pt);
        gs.paramTypes.push_back(pt);
    }
    gs.ret = ge->fn->returnType ? resolveType(ge->fn->returnType) : T_.voidTy();
    curModule_ = savedMod;
    scope_ = savedScope;
    return gs;
}

Entity* Checker::instantiateFn(Entity* ge, const std::vector<const Type*>& args, SourceLocation loc) {
    auto it = ge->instances.find(args);
    if (it != ge->instances.end()) return it->second;

    auto* nf = reparse(ge->fn);
    if (!nf || !(nf->is(ASTNodeKind::FnDecl) || nf->is(ASTNodeKind::AsyncFnDecl) || nf->is(ASTNodeKind::GeneratorFnDecl))) {
        err(DiagID::TYPE_Unsupported, loc, "cannot instantiate '" + std::string(ge->name) + "'");
        return ge;
    }
    FnDecl* fn = nf->as<FnDecl>();
    fn->decorators = ge->fn->decorators;

    Entity* ie = prog_.newEntity(EntityKind::Fn, ge->name);
    ie->decl = fn; ie->fn = fn; ie->module = ge->module;
    ie->linkName = mangle("", std::string(ge->name) + argList(args));
    ie->scope = newTypeScope(&modInfo_[ge->module].scope, paramNames(ge->fn->generics), args);
    ge->instances[args] = ie;                       // register first: recursion refers to itself

    ModuleDecl* savedMod = curModule_;
    Scope* savedScope = scope_;
    curModule_ = ge->module;
    scope_ = static_cast<Scope*>(ie->scope);
    std::vector<const Type*> ps;
    for (auto* p : fn->params) {
        if (p->isSelf) continue;
        const Type* pt = p->type ? resolveType(p->type) : T_.errorTy();
        if (p->isVariadic) pt = T_.listOf(pt);
        ps.push_back(pt);
    }
    const Type* ret = fn->returnType ? resolveType(fn->returnType) : T_.voidTy();
    ie->type = T_.fnType(std::move(ps), ret);
    checkParamDefaults(ie);
    curModule_ = savedMod;
    scope_ = savedScope;

    prog_.functions.push_back(ie);
    if (fn->body) pending_.push_back({ie, nullptr});
    return ie;
}

const Type* Checker::checkGenericCall(ExprNode*& e, CallExpr* c, Entity* ge, const Type* expected) {
    const SourceLocation loc = e->location();
    GenericSig& gs = genericSigOf(ge);
    std::vector<const Type*> b(gs.names.size(), nullptr);

    for (size_t i = 0; i < c->typeArgs.size() && i < b.size(); ++i) b[i] = resolveType(c->typeArgs[i]);
    if (c->typeArgs.size() > b.size()) {
        err(DiagID::TYPE_WrongArgCount, loc, "'" + std::string(ge->name) + "' takes " + std::to_string(b.size()) + " type argument(s)");
        return T_.errorTy();
    }

    for (int pass = 0; pass < 2; ++pass) {      // pass 0: ordinary arguments, pass 1: lambdas
    size_t pos = 0;
    for (auto& a : c->args) {
        size_t idx = gs.paramTypes.size();
        if (!a.name.empty()) {
            size_t k = 0;
            for (auto* p : ge->fn->params) {
                if (p->isSelf) continue;
                if (p->name == a.name) { idx = k; break; }
                ++k;
            }
        } else idx = pos++;
        if (a.isSpread || idx >= gs.paramTypes.size()) continue;
        const bool isLambda = a.value->is(ASTNodeKind::LambdaExpr);
        if ((pass == 1) != isLambda) continue;
        const Type* pt = gs.paramTypes[idx];
        if (containsParam(pt)) {
            const Type* hint = substitute(pt, b);
            const Type* at = check(a.value, (containsParam(hint) && !isLambda) ? nullptr : hint);
            a.value->sem.prechecked = true;
            if (!at->isError() && !unify(pt, at, b))
                err(DiagID::TYPE_Mismatch, a.value->location(),
                    "mismatched types: parameter expects " + substitute(pt, b)->toString() + ", found " + at->toString());
        } else {
            checkCoerce(a.value, pt, "argument");
            a.value->sem.prechecked = true;
        }
    }
    }
    if (expected && gs.ret && containsParam(gs.ret)) {
        std::vector<const Type*> tmp = b;
        if (unify(gs.ret, expected, tmp)) b = tmp;
    }
    for (size_t i = 0; i < b.size(); ++i)
        if (!b[i]) {
            err(DiagID::TYPE_CannotInfer, loc, "cannot infer type parameter '" + std::string(gs.names[i]) +
                "' of '" + std::string(ge->name) + "'; specify it with " + std::string(ge->name) + "<...>(...)");
            return T_.errorTy();
        }
    Entity* inst = instantiateFn(ge, b, loc);
    return finishDirect(e, c, inst, Res::CallDirect, loc);
}

// ── generic types ─────────────────────────────────────────────────────────────

const Type* Checker::instantiateAgg(Entity* ge, const std::vector<const Type*>& args, SourceLocation loc) {
    auto it = ge->typeInstances.find(args);
    if (it != ge->typeInstances.end()) return it->second;

    const bool isStruct = ge->decl->is(ASTNodeKind::StructDecl);
    const bool isEnum = ge->decl->is(ASTNodeKind::EnumDecl);
    const TypeKind kind = isStruct ? TypeKind::Struct : isEnum ? TypeKind::Enum : TypeKind::Class;

    bool pattern = false;
    for (auto* a : args) if (containsParam(a)) pattern = true;
    if (pattern) {                                     // a type pattern used only for inference
        const Type* t = T_.nominal(kind, ge->decl, ge->name, args);
        const_cast<Type*>(t)->templateDecl = ge->decl;
        ge->typeInstances[args] = t;
        return t;
    }

    GenericParamList* gl = isStruct ? ge->decl->as<StructDecl>()->generics
                         : isEnum   ? ge->decl->as<EnumDecl>()->generics
                                    : ge->decl->as<ClassDecl>()->generics;
    if (gl->params.size() != args.size()) {
        err(DiagID::TYPE_WrongArgCount, loc, "'" + std::string(ge->name) + "' takes " + std::to_string(gl->params.size()) + " type argument(s)");
        return T_.errorTy();
    }

    DeclNode* nd = reparse(ge->decl);
    if (!nd) { err(DiagID::TYPE_Unsupported, loc, "cannot instantiate '" + std::string(ge->name) + "'"); return T_.errorTy(); }
    if (nd->is(ASTNodeKind::StructDecl)) nd->as<StructDecl>()->decorators = ge->decl->as<StructDecl>()->decorators;

    prog_.aggs.emplace_back();
    AggInfo* a = &prog_.aggs.back();
    a->decl = nd; a->name = ge->name; a->module = ge->module; a->isInstance = true;
    a->isConstEnum = isEnum && ge->decl->as<EnumDecl>()->isConst;
    a->type = T_.nominal(kind, nd, ge->name, args);
    const_cast<Type*>(a->type)->templateDecl = ge->decl;
    a->scope = newTypeScope(&modInfo_[ge->module].scope, paramNames(gl), args);
    prog_.types_.push_back(a);
    ge->typeInstances[args] = a->type;

    resolveAgg(a);
    // methods written in `impl<T> Name<T> { ... }` blocks
    for (auto* d : ge->module->decls) {
        if (!d->is(ASTNodeKind::ImplDecl)) continue;
        auto* impl = d->as<ImplDecl>();
        if (!impl->generics || impl->generics->empty() || !impl->srcTokens) continue;
        // does the impl target this template?  (compare the head name of its `forType`)
        std::string_view head;
        if (impl->forType && impl->forType->is(ASTNodeKind::GenericType)) {
            auto* gt = impl->forType->as<GenericType>();
            if (gt->base && gt->base->is(ASTNodeKind::NamedType)) head = gt->base->as<NamedType>()->name;
        }
        if (head != ge->name) continue;

        // bind the impl's own parameters by unifying its target pattern with this instance
        std::vector<std::string_view> names = paramNames(impl->generics);
        std::vector<const Type*> patterns;
        for (size_t i = 0; i < names.size(); ++i) patterns.push_back(T_.param(names[i], (uint32_t)i));
        ModuleDecl* savedMod = curModule_;
        Scope* savedScope = scope_;
        curModule_ = ge->module;
        scope_ = newTypeScope(&modInfo_[ge->module].scope, names, patterns);
        const Type* target = resolveType(impl->forType);
        scope_ = savedScope;
        curModule_ = savedMod;
        std::vector<const Type*> bound(names.size(), nullptr);
        if (!unify(target, a->type, bound)) continue;
        bool complete = true;
        for (auto* x : bound) if (!x) complete = false;
        if (!complete) continue;

        auto* ni = reparse(impl);
        if (!ni || !ni->is(ASTNodeKind::ImplDecl)) continue;
        Scope* implScope = newTypeScope(&modInfo_[ge->module].scope, names, bound);
        Scope* prevAggScope = static_cast<Scope*>(a->scope);
        a->scope = implScope;
        const Type* savedSelf = curSelf_;
        ModuleDecl* sm = curModule_;
        Scope* ss = scope_;
        curSelf_ = a->type;
        curModule_ = ge->module;
        scope_ = implScope;
        for (auto* m : ni->as<ImplDecl>()->members) addMember(a, m);
        curSelf_ = savedSelf;
        curModule_ = sm;
        scope_ = ss;
        a->scope = prevAggScope;
    }
    return a->type;
}

// `Template.Variant(args)` / `Template.Variant` where Template is a generic enum written without
// type arguments: the instance comes from the expected type, or from the variant's payload.
const Type* Checker::inferGenericEnum(Entity* ge, std::string_view variant, CallExpr* c, const Type* expected,
                                      SourceLocation loc) {
    if (expected && expected->isEnum() && expected->templateDecl == ge->decl) return expected;

    auto* ed = ge->decl->as<EnumDecl>();
    EnumVariantDecl* vd = nullptr;
    for (auto* v : ed->variants) if (v->name == variant) vd = v;
    if (!vd) {
        err(DiagID::TYPE_UnknownMember, loc, "enum '" + std::string(ge->name) + "' has no variant '" + std::string(variant) + "'");
        return T_.errorTy();
    }

    std::vector<std::string_view> names = paramNames(ed->generics);
    std::vector<const Type*> patterns;
    for (size_t i = 0; i < names.size(); ++i) patterns.push_back(T_.param(names[i], (uint32_t)i));
    std::vector<const Type*> bound(names.size(), nullptr);

    if (c) {
        ModuleDecl* savedMod = curModule_;
        Scope* savedScope = scope_;
        curModule_ = ge->module;
        scope_ = newTypeScope(&modInfo_[ge->module].scope, names, patterns);
        std::vector<const Type*> payload;
        for (auto* p : vd->dataFields) payload.push_back(p->type ? resolveType(p->type) : T_.errorTy());
        scope_ = savedScope;
        curModule_ = savedMod;
        for (size_t i = 0; i < c->args.size() && i < payload.size(); ++i) {
            const Type* at = check(c->args[i].value, containsParam(payload[i]) ? nullptr : payload[i]);
            c->args[i].value->sem.prechecked = true;
            if (!at->isError()) unify(payload[i], at, bound);
        }
    }
    for (size_t i = 0; i < bound.size(); ++i)
        if (!bound[i]) {
            err(DiagID::TYPE_CannotInfer, loc, "cannot infer type parameter '" + std::string(names[i]) + "' of '" +
                std::string(ge->name) + "'; annotate the variable or write " + std::string(ge->name) + "<...>." + std::string(variant));
            return T_.errorTy();
        }
    return instantiateAgg(ge, bound, loc);
}

// ── checking queued bodies ────────────────────────────────────────────────────

void Checker::drainPending() {
    while (!pending_.empty()) {
        Pending p = pending_.front();
        pending_.pop_front();
        const Type* savedSelf = curSelf_;
        ModuleDecl* savedMod = curModule_;
        Scope* savedScope = scope_;
        curModule_ = p.fn->module;
        scope_ = p.fn->scope ? static_cast<Scope*>(p.fn->scope) : &modInfo_[p.fn->module].scope;
        curSelf_ = p.owner ? p.owner->type : nullptr;
        checkFnBody(p.fn, p.owner);
        curSelf_ = savedSelf;
        curModule_ = savedMod;
        scope_ = savedScope;
    }
}

} // namespace vex::sema
