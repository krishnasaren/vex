// src/Sema/Check/CheckExpr.cpp — expressions (everything except calls and members).
#include "vex/Sema/Checker.h"

#include <cmath>
#include <limits>

namespace vex::sema {

// ── coercion ──────────────────────────────────────────────────────────────────

ExprNode* Checker::coerce(ExprNode* e, const Type* to) {
    if (e->sem.type == to) return e;
    auto* c = ast_.make<CoerceExpr>(e->location(), e);
    c->sem.type = to;
    return c;
}

const Type* Checker::checkCoerce(ExprNode*& e, const Type* target, std::string_view what) {
    const Type* t = check(e, target);
    if (t == target || t->isError() || target->isError()) return target;
    if (isImplicitlyConvertible(t, target)) {
        e = coerce(e, target);
        return target;
    }
    std::string msg = "mismatched types: expected " + target->toString() + ", found " + t->toString();
    if (!what.empty()) msg += " (" + std::string(what) + ")";
    if (t->isInt() && target->isFloat())
        msg += "; there is no implicit int -> float conversion, write " + target->toString() + "(...)";
    else if (target->isInt() && t->isInt())
        msg += "; narrowing needs an explicit cast, write " + target->toString() + "(...)";
    else if (t->isOptional() && !target->isOptional())
        msg += "; unwrap the optional value first";
    err(DiagID::TYPE_Mismatch, e->location(), std::move(msg));
    return target;
}

const Type* Checker::check(ExprNode*& e, const Type* expected) {
    if (e->sem.prechecked && e->sem.type) return e->sem.type;   // typed earlier (generic argument inference)
    const Type* t = checkInner(e, expected);
    if (!t) t = T_.errorTy();
    e->sem.type = t;
    return t;
}

// ── literals ──────────────────────────────────────────────────────────────────

static bool fitsInt(uint64_t v, bool negative, const Type* t) {
    if (t->bits >= 128) return true;
    if (t->isSigned) {
        const uint64_t lim = (uint64_t)1 << (t->bits - 1);          // 2^(n-1)
        return negative ? v <= lim : v < lim;
    }
    if (negative) return v == 0;
    return t->bits >= 64 || v < ((uint64_t)1 << t->bits);
}

const Type* Checker::checkIntLit(IntLitExpr* e, const Type* expected) {
    const Type* t = nullptr;
    switch (e->suffix) {
    case IntSuffix::None: break;
    default: t = suffixType(e->suffix); break;
    }
    if (!t) {
        const Type* ex = expected;
        while (ex && ex->isOptional()) ex = ex->elem;
        t = (ex && ex->isInt()) ? ex : T_.i64Ty();
    }
    if (!fitsInt(e->value, false, t))
        err(DiagID::TYPE_IntLiteralTooBig, e->location(),
            "literal " + std::string(e->spelling.empty() ? std::to_string(e->value) : std::string(e->spelling)) +
            " does not fit in " + t->toString());
    return t;
}

const Type* Checker::checkFloatLit(FloatLitExpr* e, const Type* expected) {
    if (e->suffix == FloatSuffix::f) return T_.f32Ty();
    const Type* ex = expected;
    while (ex && ex->isOptional()) ex = ex->elem;
    return (ex && ex->isFloat()) ? ex : T_.f64Ty();
}

// A literal with no suffix and no context of its own: it takes its type from the other
// operand of a binary expression.
static bool isUntypedNumericLit(ExprNode* e) {
    if (e->is(ASTNodeKind::IntLitExpr))   return e->as<IntLitExpr>()->suffix == IntSuffix::None;
    if (e->is(ASTNodeKind::FloatLitExpr)) return e->as<FloatLitExpr>()->suffix == FloatSuffix::None;
    if (e->is(ASTNodeKind::UnaryExpr)) {
        auto* u = e->as<UnaryExpr>();
        return (u->op == TokenKind::Minus || u->op == TokenKind::Plus) && isUntypedNumericLit(u->operand);
    }
    return false;
}

// ── dispatcher ────────────────────────────────────────────────────────────────

const Type* Checker::checkInner(ExprNode*& e, const Type* expected) {
    switch (e->kind()) {
    case ASTNodeKind::IntLitExpr:    return checkIntLit(e->as<IntLitExpr>(), expected);
    case ASTNodeKind::FloatLitExpr:  return checkFloatLit(e->as<FloatLitExpr>(), expected);
    case ASTNodeKind::StringLitExpr:
    case ASTNodeKind::MultilineStrExpr: return T_.strTy();
    case ASTNodeKind::CharLitExpr:   return T_.charTy();
    case ASTNodeKind::BoolLitExpr:   return T_.boolTy();
    case ASTNodeKind::NullLitExpr:
        if (expected && expected->isOptional()) return expected;
        return T_.nullTy();
    case ASTNodeKind::FmtStringExpr: return checkFmtString(e->as<FmtStringExpr>());
    case ASTNodeKind::IdentExpr: {
        const Type* t = checkIdent(e, e->as<IdentExpr>(), expected);
        if (e->sem.kind == (uint8_t)Res::TypeName || e->sem.kind == (uint8_t)Res::ModuleName) {
            err(DiagID::TYPE_Mismatch, e->location(),
                "expected a value, found " + std::string(e->sem.kind == (uint8_t)Res::TypeName ? "type '" : "module '") +
                std::string(e->as<IdentExpr>()->name) + "'");
            return T_.errorTy();
        }
        return t;
    }
    case ASTNodeKind::SelfExpr:
        if (!selfEntity_) {
            err(DiagID::TYPE_SelfOutsideMethod, e->location(), "'self' used outside a method");
            return T_.errorTy();
        }
        noteCapture(selfEntity_);
        e->sem.entity = selfEntity_;
        e->sem.kind = (uint8_t)Res::Local;
        return selfEntity_->type;
    case ASTNodeKind::TupleExpr:     return checkTuple(e->as<TupleExpr>(), expected);
    case ASTNodeKind::ListExpr:      return checkList(e->as<ListExpr>(), expected);
    case ASTNodeKind::MapExpr:       return checkMapLit(e->as<MapExpr>(), expected);
    case ASTNodeKind::SetExpr:       return checkSetLit(e->as<SetExpr>(), expected);
    case ASTNodeKind::StructLitExpr: return checkStructLit(e, e->as<StructLitExpr>(), expected);
    case ASTNodeKind::UnaryExpr:     return checkUnary(e, e->as<UnaryExpr>(), expected);
    case ASTNodeKind::BinaryExpr:    return checkBinary(e, e->as<BinaryExpr>(), expected);
    case ASTNodeKind::AssignExpr:    return checkAssign(e, e->as<AssignExpr>());
    case ASTNodeKind::CallExpr:      return checkCall(e, e->as<CallExpr>(), expected);
    case ASTNodeKind::IndexExpr:     return checkIndex(e, e->as<IndexExpr>());
    case ASTNodeKind::MemberExpr: {
        const Type* t = checkMember(e, e->as<MemberExpr>(), expected);
        return t;
    }
    case ASTNodeKind::CastExpr:      return checkCast(e, e->as<CastExpr>());
    case ASTNodeKind::IfExpr:        return checkIf(e, e->as<IfExpr>(), expected);
    case ASTNodeKind::MatchExpr:     return checkMatchExpr(e, e->as<MatchExpr>(), expected);
    case ASTNodeKind::BlockExpr:     return checkBlockExpr(e->as<BlockExpr>()->block, expected);
    case ASTNodeKind::CoerceExpr:    return e->sem.type;
    case ASTNodeKind::LambdaExpr:    return checkLambda(e, e->as<LambdaExpr>(), expected);
    case ASTNodeKind::ErrorPropExpr: return checkErrorProp(e, e->as<ErrorPropExpr>());
    case ASTNodeKind::NullCoalesceExpr: return checkNullCoalesce(e, e->as<NullCoalesceExpr>(), expected);
    case ASTNodeKind::SafeCallExpr:  return checkSafeCall(e, e->as<SafeCallExpr>());
    case ASTNodeKind::ComptimeExpr:  return check(e->as<ComptimeExpr>()->inner, expected);
    case ASTNodeKind::UnsafeExpr: {
        bool saved = fn_->inUnsafe;
        fn_->inUnsafe = true;
        const Type* t = check(e->as<UnsafeExpr>()->inner, expected);
        fn_->inUnsafe = saved;
        return t;
    }
    case ASTNodeKind::TypeQueryExpr: {
        auto* q = e->as<TypeQueryExpr>();
        resolveType(q->type);
        return T_.u64Ty();
    }
    case ASTNodeKind::ImplicitMemberExpr: {
        auto* im = e->as<ImplicitMemberExpr>();
        AggInfo* a = expected ? aggOf(expected) : nullptr;
        const VariantInfo* v = (a && a->type->isEnum()) ? a->variant(im->member) : nullptr;
        if (!v) {
            err(DiagID::TYPE_CannotInfer, e->location(),
                "cannot infer the enum type for '." + std::string(im->member) + "' here");
            return T_.errorTy();
        }
        if (!v->payload.empty()) {
            err(DiagID::TYPE_WrongArgCount, e->location(), "variant '" + std::string(im->member) + "' needs arguments");
            return T_.errorTy();
        }
        e->sem.kind = (uint8_t)Res::UnitVariant;
        e->sem.index = v->index;
        return a->type;
    }
    case ASTNodeKind::RangeExpr:
        unsupported(e->location(), "range values outside 'for' loops and slicing");
        return T_.errorTy();
    default:
        unsupported(e->location(), "this expression form");
        return T_.errorTy();
    }
}

const Type* Checker::suffixType(IntSuffix s) const {
    switch (s) {
    case IntSuffix::L:   return T_.intTy(64, true);
    case IntSuffix::u:   return T_.intTy(64, false);
    case IntSuffix::u8:  return T_.intTy(8, false);
    case IntSuffix::u16: return T_.intTy(16, false);
    case IntSuffix::u32: return T_.intTy(32, false);
    case IntSuffix::u64: return T_.intTy(64, false);
    case IntSuffix::i8:  return T_.intTy(8, true);
    case IntSuffix::i16: return T_.intTy(16, true);
    case IntSuffix::i32: return T_.intTy(32, true);
    case IntSuffix::i64: return T_.intTy(64, true);
    default: return nullptr;
    }
}

// ── names ─────────────────────────────────────────────────────────────────────

void Checker::ensureGlobal(Entity* e) {
    if (e->isResolved) return;
    e->isResolved = true;                       // cycles fall through with a null type
    ModuleDecl* savedMod = curModule_;
    Scope* savedScope = scope_;
    FnContext* savedFn = fn_;
    const Type* savedSelf = curSelf_;
    Entity* savedSelfEntity = selfEntity_;
    curModule_ = e->module;
    scope_ = &modInfo_[e->module].scope;
    curSelf_ = nullptr;
    selfEntity_ = nullptr;
    FnContext ctx;
    fn_ = &ctx;
    if (e->kind == EntityKind::Global) {
        auto* vd = e->decl->as<VarDecl>();
        const Type* declared = vd->type ? resolveType(vd->type) : nullptr;
        if (vd->initializer) {
            const Type* t = declared ? checkCoerce(vd->initializer, declared, "global initializer")
                                     : check(vd->initializer, nullptr);
            e->type = declared ? declared : t;
        } else {
            e->type = declared ? declared : T_.errorTy();
            if (!declared) err(DiagID::TYPE_CannotInfer, vd->location(), "global variable needs a type or an initializer");
        }
        prog_.globals.push_back(e);
    } else if (e->kind == EntityKind::Const) {
        auto* cd = e->decl->as<ConstDecl>();
        const Type* declared = cd->type ? resolveType(cd->type) : nullptr;
        const Type* t = declared ? checkCoerce(cd->value, declared, "constant") : check(cd->value, nullptr);
        e->type = declared ? declared : t;
        e->constValue = cd->value;
        prog_.globals.push_back(e);
    }
    fn_ = savedFn;
    curModule_ = savedMod;
    scope_ = savedScope;
    curSelf_ = savedSelf;
    selfEntity_ = savedSelfEntity;
}

const Type* Checker::checkIdent(ExprNode*& e, IdentExpr* id, const Type* expected) {
    (void)expected;
    Entity* en = lookup(id->name);
    if (!en) {
        err(DiagID::SEMA_UndefinedName, e->location(), "use of undeclared identifier '" + std::string(id->name) + "'");
        return T_.errorTy();
    }
    e->sem.entity = en;
    switch (en->kind) {
    case EntityKind::Local: case EntityKind::Param:
        noteCapture(en);
        e->sem.kind = (uint8_t)Res::Local;
        return en->type ? en->type : T_.errorTy();
    case EntityKind::Global:
        ensureGlobal(en);
        e->sem.kind = (uint8_t)Res::Global;
        return en->type ? en->type : T_.errorTy();
    case EntityKind::Const:
        ensureGlobal(en);
        e->sem.kind = (uint8_t)Res::ConstVal;
        return en->type ? en->type : T_.errorTy();
    case EntityKind::Fn:
        if (en->isGeneric) { unsupported(e->location(), "using a generic function as a value"); return T_.errorTy(); }
        e->sem.kind = (uint8_t)Res::FnRef;
        return en->type ? en->type : T_.errorTy();
    case EntityKind::Type:
        e->sem.kind = (uint8_t)Res::TypeName;
        return typeOfEntity(en) ? typeOfEntity(en) : T_.errorTy();
    case EntityKind::Module:
        e->sem.kind = (uint8_t)Res::ModuleName;
        return T_.voidTy();
    case EntityKind::Variant:
        e->sem.kind = (uint8_t)Res::UnitVariant;
        return en->type ? en->type : T_.errorTy();
    }
    return T_.errorTy();
}

// ── places & mutability ───────────────────────────────────────────────────────

// 0 = not a place, 1 = immutable place, 2 = mutable place
int Checker::placeKind(ExprNode* e) {
    switch (e->kind()) {
    case ASTNodeKind::IdentExpr: {
        Entity* en = e->sem.entity;
        if (!en) return 0;
        if (en->kind == EntityKind::Local || en->kind == EntityKind::Param || en->kind == EntityKind::Global)
            return en->isMutable ? 2 : 1;
        return 0;
    }
    case ASTNodeKind::SelfExpr:
        return selfEntity_ && selfEntity_->isMutable ? 2 : 1;
    case ASTNodeKind::MemberExpr: {
        auto* m = e->as<MemberExpr>();
        const Type* bt = m->base->sem.type;
        if (!bt) return 0;
        if (bt->kind == TypeKind::Ref) return bt->isMutRef ? 2 : 1;
        if (bt->kind == TypeKind::Owned || bt->kind == TypeKind::Shared || bt->kind == TypeKind::Class ||
            bt->kind == TypeKind::Ptr)
            return 2;
        if (e->sem.kind != (uint8_t)Res::Field && e->sem.kind != (uint8_t)Res::TupleField) return 0;
        int b = placeKind(m->base);
        return b;
    }
    case ASTNodeKind::IndexExpr: {
        auto* ix = e->as<IndexExpr>();
        const Type* bt = ix->base->sem.type;
        if (!bt) return 0;
        if (bt->kind == TypeKind::Ref) return bt->isMutRef ? 2 : 1;
        if (bt->kind == TypeKind::Ptr) return 2;
        return placeKind(ix->base);
    }
    case ASTNodeKind::UnaryExpr: {
        auto* u = e->as<UnaryExpr>();
        if (u->op != TokenKind::Star) return 0;
        const Type* ot = u->operand->sem.type;
        if (!ot) return 0;
        if (ot->kind == TypeKind::Ref) return ot->isMutRef ? 2 : 1;
        if (ot->kind == TypeKind::Ptr || ot->kind == TypeKind::Owned) return 2;
        return 0;
    }
    case ASTNodeKind::CoerceExpr:
        return 0;
    default:
        return 0;
    }
}

bool Checker::requireMutablePlace(ExprNode* e, std::string_view action) {
    int k = placeKind(e);
    if (k == 2) return true;
    if (k == 0) {
        err(DiagID::TYPE_Mismatch, e->location(), "cannot " + std::string(action) + " a value that is not a variable, field or element");
    } else {
        std::string what = "the value";
        if (e->is(ASTNodeKind::IdentExpr)) what = "'" + std::string(e->as<IdentExpr>()->name) + "'";
        err(DiagID::TYPE_NotMutable, e->location(),
            "cannot " + std::string(action) + " " + what + " because it is immutable; declare it with 'var'");
    }
    return false;
}

// ── tuples, lists, struct literals ────────────────────────────────────────────

const Type* Checker::checkTuple(TupleExpr* t, const Type* expected) {
    std::vector<const Type*> el;
    const Type* ex = (expected && expected->kind == TypeKind::Tuple && expected->elems.size() == t->elements.size())
        ? expected : nullptr;
    for (size_t i = 0; i < t->elements.size(); ++i)
        el.push_back(check(t->elements[i], ex ? ex->elems[i] : nullptr));
    if (el.empty()) return T_.voidTy();
    return T_.tupleOf(std::move(el));
}

const Type* Checker::checkList(ListExpr* l, const Type* expected) {
    const Type* elemExp = nullptr;
    const Type* fixedArray = nullptr;
    if (expected) {
        if (expected->kind == TypeKind::List || expected->kind == TypeKind::Slice) elemExp = expected->elem;
        else if (expected->kind == TypeKind::Array) { elemExp = expected->elem; fixedArray = expected; }
    }
    if (l->elements.empty()) {
        if (!elemExp) {
            err(DiagID::TYPE_EmptyCollectionNoCtx, l->location(), "cannot infer the element type of an empty list; add a type annotation");
            return T_.errorTy();
        }
        return fixedArray ? fixedArray : T_.listOf(elemExp);
    }
    const Type* et = elemExp;
    for (size_t i = 0; i < l->elements.size(); ++i) {
        if (!et) { et = check(l->elements[i], nullptr); continue; }
        checkCoerce(l->elements[i], et, "list element");
    }
    if (fixedArray) {
        if (fixedArray->count != l->elements.size())
            err(DiagID::TYPE_Mismatch, l->location(), "array literal has " + std::to_string(l->elements.size()) +
                " elements but the type expects " + std::to_string(fixedArray->count));
        return fixedArray;
    }
    return T_.listOf(et);
}

bool Checker::isHashKey(const Type* t) {
    switch (t->kind) {
    case TypeKind::Int: return t->bits <= 64;
    case TypeKind::Char: case TypeKind::Bool: case TypeKind::Str: return true;
    case TypeKind::Enum: { AggInfo* a = aggOf(t); return a && a->isConstEnumLike(); }
    default: return false;
    }
}

const Type* Checker::checkMapLit(MapExpr* m, const Type* expected) {
    const Type* kt = nullptr;
    const Type* vt = nullptr;
    if (expected && expected->kind == TypeKind::Map) { kt = expected->key; vt = expected->elem; }
    if (m->entries.empty()) {
        if (!kt) { err(DiagID::TYPE_EmptyCollectionNoCtx, m->location(), "cannot infer the key and value types of an empty map; add a type annotation"); return T_.errorTy(); }
    }
    for (auto& en : m->entries) {
        if (!kt) { kt = check(en.key, nullptr); vt = check(en.value, nullptr); continue; }
        checkCoerce(en.key, kt, "map key");
        checkCoerce(en.value, vt, "map value");
    }
    if (kt && !kt->isError() && !isHashKey(kt)) {
        err(DiagID::TYPE_Mismatch, m->location(), "type " + kt->toString() + " cannot be used as a map key (use integers, char, bool, str or plain enums)");
        return T_.errorTy();
    }
    return T_.mapOf(kt, vt);
}

const Type* Checker::checkSetLit(SetExpr* s, const Type* expected) {
    const Type* et = (expected && expected->kind == TypeKind::Set) ? expected->elem : nullptr;
    if (s->elements.empty() && !et) {
        err(DiagID::TYPE_EmptyCollectionNoCtx, s->location(), "cannot infer the element type of an empty set; add a type annotation");
        return T_.errorTy();
    }
    for (auto*& el : s->elements) {
        if (!et) { et = check(el, nullptr); continue; }
        checkCoerce(el, et, "set element");
    }
    if (et && !et->isError() && !isHashKey(et)) {
        err(DiagID::TYPE_Mismatch, s->location(), "type " + et->toString() + " cannot be stored in a set (use integers, char, bool, str or plain enums)");
        return T_.errorTy();
    }
    return T_.setOf(et);
}

const Type* Checker::checkStructLit(ExprNode*& e, StructLitExpr* s, const Type* expected) {
    (void)e;
    const Type* t = nullptr;
    // the type name is an identifier, `Self`, or a module-qualified path
    ExprNode* tn = s->typeName;
    if (tn && tn->is(ASTNodeKind::IdentExpr)) {
        auto name = tn->as<IdentExpr>()->name;
        if (name == "Self" && curSelf_) t = curSelf_;
        else if (Entity* en = lookup(name); en && en->kind == EntityKind::Type) {
            if (en->isGeneric) {
                if (!s->typeArgs.empty()) {
                    std::vector<const Type*> targs;
                    for (auto* ta : s->typeArgs) targs.push_back(resolveType(ta));
                    t = instantiateAgg(en, targs, s->location());
                } else if (expected && expected->isNominal() && expected->templateDecl == en->decl) {
                    t = expected;                       // Stack { ... } where a Stack<T> is expected
                } else {
                    err(DiagID::TYPE_CannotInfer, s->location(), "cannot infer the type arguments of '" + std::string(name) + "'; write " + std::string(name) + "<...> { ... }");
                    return T_.errorTy();
                }
            } else {
                t = typeOfEntity(en);
            }
        }
        else { err(DiagID::SEMA_UndefinedName, tn->location(), "unknown type '" + std::string(name) + "'"); return T_.errorTy(); }
    } else if (tn && tn->is(ASTNodeKind::MemberExpr)) {
        auto* m = tn->as<MemberExpr>();
        if (m->base->is(ASTNodeKind::IdentExpr)) {
            Entity* mod = lookup(m->base->as<IdentExpr>()->name);
            if (mod && mod->kind == EntityKind::Module) {
                auto& ns = modInfo_[mod->module].scope.names;
                auto it = ns.find(m->member);
                if (it != ns.end() && it->second->kind == EntityKind::Type) t = typeOfEntity(it->second);
            }
        }
    } else if (!tn && expected) {
        t = expected;
    }
    if (!t) { err(DiagID::SEMA_UndefinedName, s->location(), "unknown struct type in literal"); return T_.errorTy(); }
    if (t->isError()) return t;

    AggInfo* a = aggOf(t);
    if (!a || !t->isStruct()) {
        err(DiagID::TYPE_Mismatch, s->location(), "'" + t->toString() + "' is not a struct and cannot use a struct literal");
        return T_.errorTy();
    }
    resolveAgg(a);

    std::vector<bool> given(a->fields.size(), false);
    if (s->spreadFrom) checkCoerce(s->spreadFrom, t, "struct update source");
    for (auto& f : s->fields) {
        const FieldInfo* fi = a->field(f.name);
        if (!fi) {
            err(DiagID::TYPE_UnknownMember, f.loc, "struct '" + std::string(a->name) + "' has no field '" + std::string(f.name) + "'");
            check(f.value, nullptr);
            continue;
        }
        if (given[fi->index])
            err(DiagID::TYPE_Mismatch, f.loc, "field '" + std::string(f.name) + "' is initialised twice");
        given[fi->index] = true;
        checkCoerce(f.value, fi->type, "field '" + std::string(f.name) + "'");
    }
    if (!s->spreadFrom)
        for (auto& fi : a->fields)
            if (!given[fi.index] && !fi.defaultValue)
                err(DiagID::TYPE_Mismatch, s->location(), "missing field '" + std::string(fi.name) + "' in initialiser of '" + std::string(a->name) + "'");
    return t;
}

// ── formatted strings ─────────────────────────────────────────────────────────

const Type* Checker::checkFmtString(FmtStringExpr* f) {
    for (auto& seg : f->segments) {
        if (seg.kind != FmtSegment::Kind::Expr || !seg.expr) continue;
        const Type* t = check(seg.expr, nullptr);
        if (t->isError()) continue;
        switch (t->kind) {
        case TypeKind::Int: case TypeKind::Float: case TypeKind::Bool: case TypeKind::Char: case TypeKind::Str:
            break;
        default:
            unsupported(seg.expr->location(), "formatting a value of type " + t->toString());
        }
    }
    return T_.strTy();
}

// ── unary / binary / assignment ───────────────────────────────────────────────

const Type* Checker::checkUnary(ExprNode*& e, UnaryExpr* u, const Type* expected) {
    switch (u->op) {
    case TokenKind::Minus: case TokenKind::Plus: {
        const Type* t = check(u->operand, expected && expected->isNumeric() ? expected : nullptr);
        if (t->isError()) return t;
        if (!t->isNumeric()) { err(DiagID::TYPE_Mismatch, e->location(), "unary '-' needs a number, found " + t->toString()); return T_.errorTy(); }
        if (u->op == TokenKind::Minus && t->isInt() && !t->isSigned) {
            if (u->operand->is(ASTNodeKind::IntLitExpr)) err(DiagID::TYPE_IntLiteralTooBig, e->location(), "negative literal does not fit in " + t->toString());
            else err(DiagID::TYPE_Mismatch, e->location(), "cannot negate an unsigned integer");
        }
        // a negated literal must fit the signed range, e.g. -128 in int8
        if (u->op == TokenKind::Minus && u->operand->is(ASTNodeKind::IntLitExpr) && t->isInt() && t->isSigned) {
            uint64_t v = u->operand->as<IntLitExpr>()->value;
            if (!fitsInt(v, true, t)) err(DiagID::TYPE_IntLiteralTooBig, e->location(), "literal does not fit in " + t->toString());
        }
        return t;
    }
    case TokenKind::Bang: case TokenKind::KW_not: {
        checkCoerce(u->operand, T_.boolTy(), "operand of '!'");
        return T_.boolTy();
    }
    case TokenKind::Tilde: {
        const Type* t = check(u->operand, expected && expected->isInt() ? expected : nullptr);
        if (!t->isError() && !t->isInt()) { err(DiagID::TYPE_Mismatch, e->location(), "'~' needs an integer, found " + t->toString()); return T_.errorTy(); }
        return t;
    }
    case TokenKind::Amp: {
        const Type* hint = nullptr;
        if (expected && expected->isRef()) hint = expected->elem;
        const Type* t = check(u->operand, hint);
        if (t->isError()) return t;
        if (u->isMutBorrow) {
            if (!requireMutablePlace(u->operand, "borrow mutably")) return T_.errorTy();
        } else if (placeKind(u->operand) == 0 && !u->operand->is(ASTNodeKind::IdentExpr)) {
            // borrowing a temporary is allowed; it lives until the end of the statement
        }
        return T_.refTo(t, u->isMutBorrow);
    }
    case TokenKind::Star: {
        const Type* t = check(u->operand, nullptr);
        if (t->isError()) return t;
        if (t->kind == TypeKind::Ref || t->kind == TypeKind::Ptr || t->kind == TypeKind::Owned || t->kind == TypeKind::Shared) {
            if (t->kind == TypeKind::Ptr && !fn_->inUnsafe)
                err(DiagID::TYPE_Mismatch, e->location(), "dereferencing a raw pointer requires an 'unsafe' block");
            return t->elem;
        }
        err(DiagID::TYPE_Mismatch, e->location(), "cannot dereference a value of type " + t->toString());
        return T_.errorTy();
    }
    case TokenKind::PlusPlus: case TokenKind::MinusMinus: {
        const Type* t = check(u->operand, nullptr);
        if (t->isError()) return t;
        if (!t->isInt()) { err(DiagID::TYPE_Mismatch, e->location(), "'++'/'--' need an integer variable, found " + t->toString()); return T_.errorTy(); }
        requireMutablePlace(u->operand, "modify");
        return t;
    }
    case TokenKind::KW_move: case TokenKind::KW_copy: {
        const Type* t = check(u->operand, expected);
        if (u->op == TokenKind::KW_copy && !isCopyType(t) && !t->isError())
            err(DiagID::TYPE_Mismatch, e->location(), "'copy' needs a Copy type, found " + t->toString());
        return t;
    }
    default:
        unsupported(e->location(), "this unary operator");
        return T_.errorTy();
    }
}

// Brings both operands of a binary operator to one type, applying RULE T7 widening.
const Type* Checker::unifyOperands(ExprNode*& l, ExprNode*& r, const Type* lt, const Type* rt, SourceLocation loc,
                                   std::string_view opName) {
    if (lt->isError() || rt->isError()) return T_.errorTy();
    if (lt == rt) return lt;
    if (isImplicitlyConvertible(lt, rt) && !rt->isOptional()) { l = coerce(l, rt); return rt; }
    if (isImplicitlyConvertible(rt, lt) && !lt->isOptional()) { r = coerce(r, lt); return lt; }
    std::string msg = "cannot apply '" + std::string(opName) + "' to " + lt->toString() + " and " + rt->toString();
    if ((lt->isInt() && rt->isFloat()) || (lt->isFloat() && rt->isInt()))
        msg += "; mixing int and float needs an explicit conversion (RULE T7)";
    err(DiagID::TYPE_Mismatch, loc, std::move(msg));
    return T_.errorTy();
}

static const char* opSpelling(TokenKind k) {
    switch (k) {
    case TokenKind::Plus: return "+";   case TokenKind::Minus: return "-";
    case TokenKind::Star: return "*";   case TokenKind::Slash: return "/";
    case TokenKind::Percent: return "%";
    case TokenKind::Eq: return "==";    case TokenKind::NotEq: return "!=";
    case TokenKind::Less: return "<";   case TokenKind::LessEq: return "<=";
    case TokenKind::Greater: return ">";case TokenKind::GreaterEq: return ">=";
    case TokenKind::AmpAmp: return "&&";case TokenKind::PipePipe: return "||";
    case TokenKind::Amp: return "&";    case TokenKind::Pipe: return "|";
    case TokenKind::Caret: return "^";  case TokenKind::LShift: return "<<";
    case TokenKind::RShift: return ">>";
    default: return "?";
    }
}

const Type* Checker::checkBinary(ExprNode*& e, BinaryExpr* b, const Type* expected) {
    const TokenKind op = b->op;
    const bool isLogic = op == TokenKind::AmpAmp || op == TokenKind::PipePipe || op == TokenKind::KW_and || op == TokenKind::KW_or;
    if (isLogic) {
        checkCoerce(b->left, T_.boolTy(), "operand of logical operator");
        checkCoerce(b->right, T_.boolTy(), "operand of logical operator");
        return T_.boolTy();
    }

    const bool isCmp = op == TokenKind::Eq || op == TokenKind::NotEq || op == TokenKind::Less ||
                       op == TokenKind::LessEq || op == TokenKind::Greater || op == TokenKind::GreaterEq;
    const Type* hint = (!isCmp && expected && expected->isNumeric()) ? expected : nullptr;

    // An untyped literal on the left takes the right operand's type, not the other way round.
    const Type *lt, *rt;
    if (isUntypedNumericLit(b->left) && !isUntypedNumericLit(b->right)) {
        rt = check(b->right, hint);
        lt = check(b->left, rt->isNumeric() ? rt : hint);
    } else {
        lt = check(b->left, hint);
        rt = check(b->right, lt->isNumeric() ? lt : (lt->isOptional() ? lt : nullptr));
    }
    if (lt->isError() || rt->isError()) return isCmp ? T_.boolTy() : T_.errorTy();

    // `x == null`: the literal stays of type null instead of adopting x's optional type.
    if (isCmp) {
        if (b->right->is(ASTNodeKind::NullLitExpr)) { rt = T_.nullTy(); b->right->sem.type = rt; }
        if (b->left->is(ASTNodeKind::NullLitExpr))  { lt = T_.nullTy(); b->left->sem.type = lt; }
    }

    const char* name = opSpelling(op);

    if (isCmp) {
        // x == null / x != null on optionals
        if ((op == TokenKind::Eq || op == TokenKind::NotEq) &&
            ((lt->isOptional() && rt->kind == TypeKind::Null) || (rt->isOptional() && lt->kind == TypeKind::Null))) {
            return T_.boolTy();
        }
        const Type* t = unifyOperands(b->left, b->right, lt, rt, e->location(), name);
        if (t->isError()) return T_.boolTy();
        const bool ordered = op != TokenKind::Eq && op != TokenKind::NotEq;
        bool ok = t->isNumeric() || t->kind == TypeKind::Char || t->isStr() || t->isBool() ||
                  (!ordered && (t->kind == TypeKind::Enum || t->kind == TypeKind::Ptr));
        if (t->kind == TypeKind::Enum) {
            AggInfo* a = aggOf(t);
            ok = a && !ordered && a->isConstEnumLike();
            if (!ok && a && !ordered) { unsupported(e->location(), "'==' on an enum with payloads"); return T_.boolTy(); }
        }
        if (ordered && (t->isBool())) ok = false;
        if (!ok) err(DiagID::TYPE_Mismatch, e->location(), "cannot compare values of type " + t->toString() + " with '" + name + "'");
        return T_.boolTy();
    }

    if (op == TokenKind::Plus && lt->isStr() && rt->isStr()) return T_.strTy();

    const Type* t = unifyOperands(b->left, b->right, lt, rt, e->location(), name);
    if (t->isError()) return t;

    switch (op) {
    case TokenKind::Plus: case TokenKind::Minus: case TokenKind::Star: case TokenKind::Slash: case TokenKind::Percent:
        if (!t->isNumeric()) { err(DiagID::TYPE_Mismatch, e->location(), "operator '" + std::string(name) + "' needs numbers, found " + t->toString()); return T_.errorTy(); }
        if ((op == TokenKind::Slash || op == TokenKind::Percent) && t->isInt() && b->right->is(ASTNodeKind::IntLitExpr) &&
            b->right->as<IntLitExpr>()->value == 0)
            err(DiagID::ARITH_DivByZeroConst, e->location(), "division by zero");
        return t;
    case TokenKind::Amp: case TokenKind::Pipe: case TokenKind::Caret:
        if (!t->isInt() && !t->isBool()) { err(DiagID::TYPE_Mismatch, e->location(), "bitwise '" + std::string(name) + "' needs integers, found " + t->toString()); return T_.errorTy(); }
        return t;
    case TokenKind::LShift: case TokenKind::RShift:
        if (!t->isInt()) { err(DiagID::TYPE_Mismatch, e->location(), "shift needs integers, found " + t->toString()); return T_.errorTy(); }
        return t;
    default:
        unsupported(e->location(), "this binary operator");
        return T_.errorTy();
    }
}

const Type* Checker::checkAssign(ExprNode*& e, AssignExpr* a) {
    // tuple assignment  a, b = b, a   (RULE V6)
    if (a->target->is(ASTNodeKind::TupleExpr)) {
        auto* tt = a->target->as<TupleExpr>();
        if (!a->value->is(ASTNodeKind::TupleExpr) || a->value->as<TupleExpr>()->elements.size() != tt->elements.size() ||
            a->op != TokenKind::Assign) {
            err(DiagID::TYPE_Mismatch, e->location(), "tuple assignment needs the same number of values on the right");
            return T_.voidTy();
        }
        auto* vt = a->value->as<TupleExpr>();
        for (size_t i = 0; i < tt->elements.size(); ++i) {
            const Type* tgt = check(tt->elements[i], nullptr);
            requireMutablePlace(tt->elements[i], "assign to");
            checkCoerce(vt->elements[i], tgt, "assigned value");
            vt->elements[i]->sem.type = tgt;
        }
        tt->sem.type = T_.voidTy();
        vt->sem.type = T_.voidTy();
        return T_.voidTy();
    }

    const Type* tt = check(a->target, nullptr);
    if (!tt->isError()) requireMutablePlace(a->target, "assign to");

    if (a->op == TokenKind::Assign) {
        checkCoerce(a->value, tt, "assigned value");
        return T_.voidTy();
    }

    // compound:  +=  -=  *=  /=  %=  &=  |=  ^=  <<=  >>=
    const Type* vt = check(a->value, tt->isNumeric() ? tt : nullptr);
    if (tt->isError() || vt->isError()) return T_.voidTy();
    if (a->op == TokenKind::PlusAssign && tt->isStr() && vt->isStr()) return T_.voidTy();
    if (vt != tt) {
        if (isImplicitlyConvertible(vt, tt)) a->value = coerce(a->value, tt);
        else err(DiagID::TYPE_Mismatch, e->location(), "cannot apply compound assignment to " + tt->toString() + " and " + vt->toString());
    }
    switch (a->op) {
    case TokenKind::PlusAssign: case TokenKind::MinusAssign: case TokenKind::StarAssign:
    case TokenKind::SlashAssign: case TokenKind::PercentAssign:
        if (!tt->isNumeric()) err(DiagID::TYPE_Mismatch, e->location(), "compound assignment needs a number, found " + tt->toString());
        break;
    default:
        if (!tt->isInt() && !tt->isBool()) err(DiagID::TYPE_Mismatch, e->location(), "compound assignment needs an integer, found " + tt->toString());
        break;
    }
    return T_.voidTy();
}

// ── casts, if, match, blocks ──────────────────────────────────────────────────

// Is an explicit numeric / char / bool conversion allowed between these types?
static bool castAllowed(const Type* from, const Type* to) {
    auto num = [](const Type* t) { return t->isNumeric() || t->kind == TypeKind::Char || t->isBool() ||
                                          t->kind == TypeKind::Enum; };
    if (num(from) && num(to)) {
        if (to->isBool() && !from->isBool()) return false;
        if (to->kind == TypeKind::Enum) return false;
        if (from->isFloat() && to->kind == TypeKind::Char) return false;
        return true;
    }
    if ((from->kind == TypeKind::Ptr || from->kind == TypeKind::Ref) && to->kind == TypeKind::Ptr) return true;
    if (from->kind == TypeKind::Ptr && to->isInt()) return true;
    if (from->isInt() && to->kind == TypeKind::Ptr) return true;
    return from == to;
}

const Type* Checker::checkCast(ExprNode*& e, CastExpr* c) {
    const Type* target = resolveType(c->targetType);
    const Type* from = check(c->expr, nullptr);
    if (from->isError() || target->isError()) return target;
    if (!castAllowed(from, target))
        err(DiagID::TYPE_Mismatch, e->location(), "cannot cast " + from->toString() + " to " + target->toString());
    return target;
}

// Joins the types of two alternative branches (if/else, match arms) — RULE INF10.
const Type* Checker::joinTypes(ExprNode*& a, const Type* at, ExprNode*& b, const Type* bt, SourceLocation loc) {
    if (at == bt) return at;
    if (at->isNever()) return bt;
    if (bt->isNever()) return at;
    if (at->isError() || bt->isError()) return T_.errorTy();
    if (at->kind == TypeKind::Null && bt->isOptional()) { a = coerce(a, bt); return bt; }
    if (bt->kind == TypeKind::Null && at->isOptional()) { b = coerce(b, at); return at; }
    if (isImplicitlyConvertible(at, bt)) { a = coerce(a, bt); return bt; }
    if (isImplicitlyConvertible(bt, at)) { b = coerce(b, at); return at; }
    err(DiagID::TYPE_MatchArmMismatch, loc, "branches have different types: " + at->toString() + " and " + bt->toString());
    return T_.errorTy();
}

const Type* Checker::checkBlockExpr(BlockStmt* b, const Type* expected) {
    checkBlock(b, true, expected);
    if (b->trailingExpr) return b->trailingExpr->sem.type ? b->trailingExpr->sem.type : T_.voidTy();
    return blockAlwaysReturns(b) ? T_.neverTy() : T_.voidTy();
}

const Type* Checker::checkIf(ExprNode*& e, IfExpr* i, const Type* expected) {
    const Type* tt;
    if (i->ifLetPattern) {
        pushScope();
        const Type* st = check(i->condition, nullptr);
        checkPattern(i->ifLetPattern, st, false);
        tt = check(i->thenBranch, expected);
        popScope();
    } else {
        checkCoerce(i->condition, T_.boolTy(), "condition");
        tt = check(i->thenBranch, expected);
    }
    if (!i->elseBranch) return T_.voidTy();
    const Type* et = check(i->elseBranch, expected ? expected : (tt->isNever() ? nullptr : tt));
    return joinTypes(i->thenBranch, tt, i->elseBranch, et, e->location());
}

const Type* Checker::checkMatchExpr(ExprNode*& e, MatchExpr* m, const Type* expected) {
    const Type* st = check(m->subject, nullptr);

    struct ArmValue { ExprNode** slot; const Type* type; SourceLocation loc; };
    std::vector<ArmValue> values;
    const Type* result = nullptr;

    for (auto* arm : m->arms) {
        pushScope();
        checkPattern(arm->pattern, st, false);
        if (arm->guard) checkCoerce(arm->guard, T_.boolTy(), "match guard");
        ArmValue v{nullptr, nullptr, arm->location()};
        const Type* hint = result ? result : expected;
        if (arm->bodyExpr) {
            v.type = check(arm->bodyExpr, hint);
            v.slot = &arm->bodyExpr;
        } else if (arm->bodyBlock) {
            v.type = checkBlockExpr(arm->bodyBlock, hint);
            if (arm->bodyBlock->trailingExpr) v.slot = &arm->bodyBlock->trailingExpr;
        }
        popScope();
        if (!v.type) continue;
        values.push_back(v);
        if (v.type->isNever() || v.type->isError()) continue;
        if (!result) { result = v.type; continue; }
        if (v.type == result) continue;
        if (result->kind == TypeKind::Null && v.type->kind != TypeKind::Null) result = T_.optionalOf(v.type);
        else if (v.type->kind == TypeKind::Null && !result->isOptional() && result->kind != TypeKind::Null)
            result = T_.optionalOf(result);
        else if (isImplicitlyConvertible(result, v.type)) result = v.type;
        else if (!isImplicitlyConvertible(v.type, result)) {
            err(DiagID::TYPE_MatchArmMismatch, v.loc,
                "match arms have different types: " + result->toString() + " and " + v.type->toString());
            result = T_.errorTy();
        }
    }

    if (result && !result->isError())
        for (auto& v : values)
            if (v.slot && v.type != result && !v.type->isNever() && !v.type->isError() &&
                isImplicitlyConvertible(v.type, result))
                *v.slot = coerce(*v.slot, result);

    checkExhaustive(st, m->arms, e->location());
    if (!result) {
        bool allNever = !values.empty();
        for (auto& v : values) if (!v.type->isNever()) allNever = false;
        return allNever ? T_.neverTy() : T_.voidTy();
    }
    return result;
}

} // namespace vex::sema
