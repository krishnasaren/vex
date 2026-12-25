// src/Sema/Check/Checker.cpp — module driver, declarations, signatures, type resolution.
#include "vex/Sema/Checker.h"

#include <algorithm>

namespace vex::sema {

// ── small helpers ─────────────────────────────────────────────────────────────

const FieldInfo* AggInfo::field(std::string_view n) const {
    for (auto& f : fields) if (f.name == n && !f.isStatic) return &f;
    return nullptr;
}

const VariantInfo* AggInfo::variant(std::string_view n) const {
    for (auto& v : variants) if (v.name == n) return &v;
    return nullptr;
}

std::string_view Checker::intern(std::string_view s) { return ast_.intern(s); }

void Checker::err(DiagID id, SourceLocation loc, std::string msg) {
    failed_ = true;
    diags_.report(id, loc, std::move(msg));
}

void Checker::unsupported(SourceLocation loc, std::string what) {
    err(DiagID::TYPE_Unsupported, loc, what + " is not supported yet");
}

std::string Checker::mangle(std::string_view owner, std::string_view name) const {
    std::string s;
    if (curModule_ && !curModule_->name.empty()) { s += std::string(curModule_->name); s += '.'; }
    if (!owner.empty()) { s += std::string(owner); s += '.'; }
    s += std::string(name);
    return s;
}

// ── scopes ────────────────────────────────────────────────────────────────────

void Checker::pushScope() {
    scopes_.emplace_back();
    scopes_.back().parent = scope_;
    scope_ = &scopes_.back();
}

void Checker::popScope() {
    scope_ = scope_->parent;
}

Entity* Checker::lookup(std::string_view name) const {
    if (name == "Self" && curSelf_) {
        if (AggInfo* a = aggOf(curSelf_)) return a->typeEntity;
    }
    for (Scope* s = scope_; s; s = s->parent) {
        auto it = s->names.find(name);
        if (it != s->names.end()) return it->second;
    }
    return nullptr;
}

Entity* Checker::declareLocal(std::string_view name, const Type* t, bool isMut, EntityKind k,
                              const void* key, SourceLocation loc) {
    (void)loc;
    Entity* e = prog_.newEntity(k, name);
    e->type = t;
    e->isMutable = isMut;
    e->fnId = fn_ ? fn_->id : 0;
    if (name != "_") scope_->names[name] = e;    // RULE V8: shadowing in an inner scope is fine
    if (key) prog_.declEntity[key] = e;
    return e;
}

// ── program driver ────────────────────────────────────────────────────────────

bool Checker::run(ModuleDecl* entry) {
    if (!entry) return false;
    checkModule(entry);
    for (auto* m : prog_.modules)
        for (auto lib : m->linkLibs) prog_.linkLibs.emplace_back(lib);

    // `main` of the entry module is the program entry point.
    auto it = modInfo_.find(entry);
    if (it != modInfo_.end()) {
        auto f = it->second.scope.names.find("main");
        if (f != it->second.scope.names.end() && f->second->kind == EntityKind::Fn)
            prog_.mainFn = f->second;
    }
    if (!failed_ && !diags_.hasErrors()) checkMoves();
    return !failed_ && !diags_.hasErrors();
}

void Checker::checkModule(ModuleDecl* mod) {
    ModuleInfo& mi = modInfo_[mod];
    if (mi.checked) return;
    if (mi.inProgress) {
        err(DiagID::SEMA_CircularImport, mod->location(),
            "circular import involving module '" + std::string(mod->name) + "'");
        return;
    }
    mi.inProgress = true;

    for (auto* imp : mod->imports)
        if (imp->resolvedModule) checkModule(imp->resolvedModule);

    ModuleDecl* savedModule = curModule_;
    Scope* savedScope = scope_;
    FnContext* savedFn = fn_;
    curModule_ = mod;
    scope_ = &modInfo_[mod].scope;
    fn_ = nullptr;

    collectModule(mod);
    resolveSignatures(mod);
    checkBodies(mod);
    drainPending();

    modInfo_[mod].checked = true;
    modInfo_[mod].inProgress = false;
    prog_.modules.push_back(mod);

    curModule_ = savedModule;
    scope_ = savedScope;
    fn_ = savedFn;
}

// ── collection: declare every top-level name ──────────────────────────────────

static std::string_view stringArg(Decorator* d) {
    if (!d || d->args.empty() || !d->args[0]) return {};
    if (d->args[0]->is(ASTNodeKind::StringLitExpr)) return d->args[0]->as<StringLitExpr>()->value;
    return {};
}

void Checker::collectModule(ModuleDecl* mod) {
    ModuleInfo& mi = modInfo_[mod];
    mi.collected = true;
    for (auto* d : mod->decls) collectDecl(d, mi);
    bindImports(mod, mi);
}

void Checker::collectDecl(DeclNode* d, ModuleInfo& mi) {
    auto declare = [&](std::string_view name, Entity* e, SourceLocation loc) {
        if (mi.scope.names.count(name)) {
            err(DiagID::SEMA_AmbiguousName, loc, "redefinition of '" + std::string(name) + "'");
            return;
        }
        mi.scope.names[name] = e;
    };

    switch (d->kind()) {
    case ASTNodeKind::FnDecl:
    case ASTNodeKind::AsyncFnDecl:
    case ASTNodeKind::GeneratorFnDecl: {
        auto* fn = d->as<FnDecl>();
        Entity* e = prog_.newEntity(EntityKind::Fn, fn->name);
        e->decl = fn; e->fn = fn; e->module = curModule_;
        e->isGeneric = fn->generics && !fn->generics->empty();
        for (auto* dec : fn->decorators)
            if (dec->name == "extern") {
                fn->isExtern = true;
                auto sym = stringArg(dec);
                fn->linkName = sym.empty() ? fn->name : sym;
            }
        e->isExtern = fn->isExtern;
        e->linkName = fn->isExtern ? std::string(fn->linkName.empty() ? fn->name : fn->linkName)
                                   : mangle("", fn->name);
        declare(fn->name, e, fn->location());
        break;
    }
    case ASTNodeKind::StructDecl: {
        auto* sd = d->as<StructDecl>();
        prog_.aggs.emplace_back();
        AggInfo* a = &prog_.aggs.back();
        a->decl = sd; a->name = sd->name; a->module = curModule_; a->isUnion = sd->isUnion;
        a->type = T_.nominal(TypeKind::Struct, sd, sd->name);
        prog_.types_.push_back(a);
        Entity* e = prog_.newEntity(EntityKind::Type, sd->name);
        e->decl = sd; e->agg = a; e->type = a->type; e->module = curModule_; a->typeEntity = e;
        e->isGeneric = sd->generics && !sd->generics->empty();
        declare(sd->name, e, sd->location());
        break;
    }
    case ASTNodeKind::EnumDecl: {
        auto* ed = d->as<EnumDecl>();
        prog_.aggs.emplace_back();
        AggInfo* a = &prog_.aggs.back();
        a->decl = ed; a->name = ed->name; a->module = curModule_;
        a->isConstEnum = ed->isConst;
        a->type = T_.nominal(TypeKind::Enum, ed, ed->name);
        prog_.types_.push_back(a);
        Entity* e = prog_.newEntity(EntityKind::Type, ed->name);
        e->decl = ed; e->agg = a; e->type = a->type; e->module = curModule_; a->typeEntity = e;
        e->isGeneric = ed->generics && !ed->generics->empty();
        declare(ed->name, e, ed->location());
        break;
    }
    case ASTNodeKind::ClassDecl: {
        auto* cd = d->as<ClassDecl>();
        prog_.aggs.emplace_back();
        AggInfo* a = &prog_.aggs.back();
        a->decl = cd; a->name = cd->name; a->module = curModule_;
        a->type = T_.nominal(TypeKind::Class, cd, cd->name);
        prog_.types_.push_back(a);
        Entity* e = prog_.newEntity(EntityKind::Type, cd->name);
        e->decl = cd; e->agg = a; e->type = a->type; e->module = curModule_; a->typeEntity = e;
        e->isGeneric = cd->generics && !cd->generics->empty();
        declare(cd->name, e, cd->location());
        break;
    }
    case ASTNodeKind::TypeAliasDecl: {
        auto* ad = d->as<TypeAliasDecl>();
        Entity* e = prog_.newEntity(EntityKind::Type, ad->name);
        e->decl = ad; e->module = curModule_; e->isResolved = false;
        declare(ad->name, e, ad->location());
        break;
    }
    case ASTNodeKind::VarDecl: {
        auto* vd = d->as<VarDecl>();
        if (vd->pattern) { unsupported(vd->location(), "destructuring in a global declaration"); break; }
        Entity* e = prog_.newEntity(EntityKind::Global, vd->name);
        e->decl = vd; e->module = curModule_; e->isMutable = vd->isMutable && !vd->isLet; e->isResolved = false;
        e->linkName = mangle("", vd->name);
        declare(vd->name, e, vd->location());
        break;
    }
    case ASTNodeKind::ConstDecl: {
        auto* cd = d->as<ConstDecl>();
        Entity* e = prog_.newEntity(EntityKind::Const, cd->name);
        e->decl = cd; e->module = curModule_; e->constValue = cd->value; e->isResolved = false;
        e->linkName = mangle("", cd->name);
        declare(cd->name, e, cd->location());
        break;
    }
    case ASTNodeKind::ImplDecl:
    case ASTNodeKind::StaticAssertDecl:
    case ASTNodeKind::EmptyDecl:
        break;   // handled in later phases
    case ASTNodeKind::TraitDecl:
    case ASTNodeKind::InterfaceDecl:
    case ASTNodeKind::DistinctDecl:
    case ASTNodeKind::BitfieldDecl:
        break;   // registered when the feature lands; use of them reports "unsupported"
    default:
        break;
    }
}

void Checker::bindImports(ModuleDecl* mod, ModuleInfo& mi) {
    for (auto* imp : mod->imports) {
        ModuleDecl* target = imp->resolvedModule;
        if (!target) continue;                       // resolver already diagnosed it
        auto& targetScope = modInfo_[target].scope;

        auto bind = [&](std::string_view name, Entity* e, SourceLocation loc) {
            auto it = mi.scope.names.find(name);
            if (it != mi.scope.names.end() && it->second != e) {
                err(DiagID::SEMA_ModuleConflict, loc,
                    "import of '" + std::string(name) + "' conflicts with an existing name");
                return;
            }
            mi.scope.names[name] = e;
        };

        if (!imp->selectiveItems.empty() || imp->isOpenImport) {
            if (imp->isOpenImport) {
                for (auto& [n, e] : targetScope.names)
                    if (e->kind != EntityKind::Module && !mi.scope.names.count(n)) mi.scope.names[n] = e;
            }
            for (auto& item : imp->selectiveItems) {
                if (item.isWildcard) {
                    for (auto& [n, e] : targetScope.names)
                        if (e->kind != EntityKind::Module && !mi.scope.names.count(n)) mi.scope.names[n] = e;
                    continue;
                }
                auto it = targetScope.names.find(item.originalName);
                if (it == targetScope.names.end()) {
                    err(DiagID::SEMA_UndefinedName, item.loc,
                        "module '" + std::string(target->name) + "' has no member '" +
                        std::string(item.originalName) + "'");
                    continue;
                }
                bind(item.localName.empty() ? item.originalName : item.localName, it->second, item.loc);
            }
            continue;
        }

        std::string_view local = imp->hasExplicitAlias && !imp->alias.empty()
            ? imp->alias
            : (imp->pathSegments.empty() ? target->name : imp->pathSegments.back());
        Entity* e = prog_.newEntity(EntityKind::Module, local);
        e->module = target;
        bind(local, e, imp->location());
    }
}

// ── type resolution ───────────────────────────────────────────────────────────

const Type* Checker::primitiveByName(std::string_view n) const {
    struct Row { const char* name; int bits; bool sign; };
    static const Row ints[] = {
        {"int8",8,true},{"int16",16,true},{"int32",32,true},{"int64",64,true},{"int128",128,true},
        {"uint8",8,false},{"uint16",16,false},{"uint32",32,false},{"uint64",64,false},{"uint128",128,false},
        {"int",64,true},{"uint",64,false},{"byte",8,false},
        {"i8",8,true},{"i16",16,true},{"i32",32,true},{"i64",64,true},{"i128",128,true},
        {"u8",8,false},{"u16",16,false},{"u32",32,false},{"u64",64,false},{"u128",128,false},
        {"isize",64,true},{"usize",64,false},
    };
    for (auto& r : ints) if (n == r.name) return T_.intTy(r.bits, r.sign);
    if (n == "float" || n == "float64" || n == "f64") return T_.f64Ty();
    if (n == "float32" || n == "f32") return T_.f32Ty();
    if (n == "bool")  return T_.boolTy();
    if (n == "char")  return T_.charTy();
    if (n == "str")   return T_.strTy();
    if (n == "void")  return T_.voidTy();
    if (n == "never") return T_.neverTy();
    if (n == "any")   return T_.anyTy();
    return nullptr;
}

bool Checker::foldInt(ExprNode* e, int64_t& out) {
    if (!e) return false;
    switch (e->kind()) {
    case ASTNodeKind::IntLitExpr:  out = static_cast<int64_t>(e->as<IntLitExpr>()->value); return true;
    case ASTNodeKind::CoerceExpr:  return foldInt(e->as<CoerceExpr>()->inner, out);
    case ASTNodeKind::UnaryExpr: {
        auto* u = e->as<UnaryExpr>();
        int64_t v;
        if (!foldInt(u->operand, v)) return false;
        if (u->op == TokenKind::Minus) { out = -v; return true; }
        if (u->op == TokenKind::Plus)  { out = v;  return true; }
        if (u->op == TokenKind::Tilde) { out = ~v; return true; }
        return false;
    }
    case ASTNodeKind::BinaryExpr: {
        auto* b = e->as<BinaryExpr>();
        int64_t l, r;
        if (!foldInt(b->left, l) || !foldInt(b->right, r)) return false;
        switch (b->op) {
        case TokenKind::Plus:  out = l + r; return true;
        case TokenKind::Minus: out = l - r; return true;
        case TokenKind::Star:  out = l * r; return true;
        case TokenKind::Slash: if (!r) return false; out = l / r; return true;
        case TokenKind::Percent: if (!r) return false; out = l % r; return true;
        case TokenKind::LShift: out = l << r; return true;
        case TokenKind::RShift: out = l >> r; return true;
        case TokenKind::Amp:   out = l & r; return true;
        case TokenKind::Pipe:  out = l | r; return true;
        case TokenKind::Caret: out = l ^ r; return true;
        default: return false;
        }
    }
    case ASTNodeKind::IdentExpr: {
        Entity* en = lookup(e->as<IdentExpr>()->name);
        if (en && en->kind == EntityKind::Const && en->constValue && en->constValue != e)
            return foldInt(en->constValue, out);
        return false;
    }
    default: return false;
    }
}

const Type* Checker::typeOfEntity(Entity* e) {
    if (e->kind != EntityKind::Type) return nullptr;
    if (!e->isResolved) {
        e->isResolved = true;                    // guards against alias cycles
        auto* ad = e->decl->as<TypeAliasDecl>();
        e->type = ad->aliasOf ? resolveType(ad->aliasOf) : T_.errorTy();
    }
    return e->type;
}

AggInfo* Checker::aggOf(const Type* t) const {
    while (t && (t->kind == TypeKind::Ref || t->kind == TypeKind::Owned || t->kind == TypeKind::Shared))
        t = t->elem;
    if (!t || !t->isNominal()) return nullptr;
    for (auto* a : prog_.types_) if (a->type == t) return a;
    return nullptr;
}

const Type* Checker::resolveType(TypeNode* tn) {
    if (!tn) return T_.voidTy();
    switch (tn->kind()) {
    case ASTNodeKind::NamedType: {
        auto name = tn->as<NamedType>()->name;
        if (name == "Self") {
            if (curSelf_) return curSelf_;
            err(DiagID::TYPE_SelfOutsideMethod, tn->location(), "'Self' used outside a type");
            return T_.errorTy();
        }
        if (Entity* e = lookup(name); e && e->kind == EntityKind::Type) {
            if (e->isGeneric) {
                unsupported(tn->location(), "use of generic type '" + std::string(name) + "' without arguments");
                return T_.errorTy();
            }
            return typeOfEntity(e);
        }
        if (auto* p = primitiveByName(name)) return p;
        err(DiagID::SEMA_UndefinedName, tn->location(), "unknown type '" + std::string(name) + "'");
        return T_.errorTy();
    }
    case ASTNodeKind::QualifiedType: {
        auto& seg = tn->as<QualifiedType>()->segments;
        Entity* e = lookup(seg.empty() ? std::string_view{} : seg[0]);
        for (size_t i = 1; e && i < seg.size(); ++i) {
            if (e->kind != EntityKind::Module) { e = nullptr; break; }
            auto& ns = modInfo_[e->module].scope.names;
            auto it = ns.find(seg[i]);
            e = it == ns.end() ? nullptr : it->second;
        }
        if (e && e->kind == EntityKind::Type && !e->isGeneric) return typeOfEntity(e);
        err(DiagID::SEMA_UndefinedName, tn->location(), "unknown type in qualified path");
        return T_.errorTy();
    }
    case ASTNodeKind::NullableType:  return T_.optionalOf(resolveType(tn->as<NullableType>()->inner));
    case ASTNodeKind::OwnedPtrType:  return T_.ownedOf(resolveType(tn->as<OwnedPtrType>()->pointee));
    case ASTNodeKind::SharedPtrType: return T_.sharedOf(resolveType(tn->as<SharedPtrType>()->pointee));
    case ASTNodeKind::BorrowType:    return T_.refTo(resolveType(tn->as<BorrowType>()->pointee), false);
    case ASTNodeKind::MutBorrowType: return T_.refTo(resolveType(tn->as<MutBorrowType>()->pointee), true);
    case ASTNodeKind::RawPtrType:    return T_.ptrTo(resolveType(tn->as<RawPtrType>()->pointee));
    case ASTNodeKind::SliceType:     return T_.listOf(resolveType(tn->as<SliceType>()->elem));
    case ASTNodeKind::SetType:       return T_.setOf(resolveType(tn->as<SetType>()->elem));
    case ASTNodeKind::MapType: {
        auto* m = tn->as<MapType>();
        return T_.mapOf(resolveType(m->key), resolveType(m->val));
    }
    case ASTNodeKind::FixedArrayType: {
        auto* a = tn->as<FixedArrayType>();
        int64_t n = 0;
        if (!foldInt(a->size, n) || n < 0) {
            err(DiagID::TYPE_Mismatch, tn->location(), "array length must be a non-negative compile-time integer");
            return T_.errorTy();
        }
        return T_.arrayOf(resolveType(a->elem), static_cast<uint64_t>(n));
    }
    case ASTNodeKind::TupleType: {
        std::vector<const Type*> el;
        for (auto* t : tn->as<TupleType>()->elements) el.push_back(resolveType(t));
        if (el.empty()) return T_.voidTy();
        return T_.tupleOf(std::move(el));
    }
    case ASTNodeKind::FnType: {
        auto* f = tn->as<FnType>();
        if (f->isAsync || f->isGenerator) { unsupported(tn->location(), "async / generator function types"); return T_.errorTy(); }
        std::vector<const Type*> ps;
        for (auto* p : f->params) ps.push_back(resolveType(p));
        return T_.fnType(std::move(ps), f->returnType ? resolveType(f->returnType) : T_.voidTy());
    }
    case ASTNodeKind::GenericType: {
        auto* gt = tn->as<GenericType>();
        Entity* en = nullptr;
        if (gt->base && gt->base->is(ASTNodeKind::NamedType)) en = lookup(gt->base->as<NamedType>()->name);
        else if (gt->base && gt->base->is(ASTNodeKind::QualifiedType)) {
            auto& seg = gt->base->as<QualifiedType>()->segments;
            en = lookup(seg.empty() ? std::string_view{} : seg[0]);
            for (size_t i = 1; en && i < seg.size(); ++i) {
                if (en->kind != EntityKind::Module) { en = nullptr; break; }
                auto& ns = modInfo_[en->module].scope.names;
                auto it = ns.find(seg[i]);
                en = it == ns.end() ? nullptr : it->second;
            }
        }
        if (!en || en->kind != EntityKind::Type || !en->isGeneric) {
            err(DiagID::TYPE_Mismatch, tn->location(), "type arguments given to a type that is not generic");
            return T_.errorTy();
        }
        std::vector<const Type*> args;
        for (auto* a : gt->args) args.push_back(resolveType(a));
        for (auto* a : args) if (a->isError()) return T_.errorTy();
        return instantiateAgg(en, args, tn->location());
    }
    default:
        err(DiagID::PARSE_InvalidType, tn->location(), "unsupported type expression");
        return T_.errorTy();
    }
}

// ── signatures ────────────────────────────────────────────────────────────────

static uint8_t selfModeOf(const Param* p) {
    if (!p || !p->isSelf) return 0;
    if (!p->isRefSelf) return 1;
    return p->isMutableBorrow ? 3 : 2;
}

void Checker::resolveSignatures(ModuleDecl* mod) {
    // 1. aliases (lazily on demand) and nominal types
    for (auto& [name, e] : modInfo_[mod].scope.names) {
        if (e->module != mod) continue;
        if (e->kind == EntityKind::Type) {
            if (!e->isResolved) typeOfEntity(e);
        }
    }
    for (size_t i = 0; i < prog_.types_.size(); ++i) {
        AggInfo* a = prog_.types_[i];
        if (a->module == mod && !a->resolved) resolveAgg(a);
    }

    // 2. free functions
    for (auto& [name, e] : modInfo_[mod].scope.names) {
        if (e->kind != EntityKind::Fn || e->module != mod || e->isGeneric) continue;
        FnDecl* fn = e->fn;
        std::vector<const Type*> ps;
        for (auto* p : fn->params) {
            if (p->isSelf) { err(DiagID::TYPE_SelfOutsideMethod, p->location(), "'self' parameter outside a method"); continue; }
            const Type* pt = p->type ? resolveType(p->type) : T_.errorTy();
            if (p->isVariadic) pt = T_.listOf(pt);
            ps.push_back(pt);
        }
        if (fn->isAsync || fn->isGenerator) unsupported(fn->location(), "async / generator functions");
        const Type* ret = fn->returnType ? resolveType(fn->returnType) : T_.voidTy();
        e->type = T_.fnType(std::move(ps), ret);
        prog_.functions.push_back(e);
    }

    // 3. `impl Type { ... }` blocks add methods to a type of this module
    for (auto* d : mod->decls) {
        if (!d->is(ASTNodeKind::ImplDecl)) continue;
        auto* impl = d->as<ImplDecl>();
        if (impl->ofTrait) { unsupported(impl->location(), "trait implementation"); continue; }
        if (impl->generics && !impl->generics->empty()) { unsupported(impl->location(), "generic impl"); continue; }
        const Type* t = resolveType(impl->forType);
        AggInfo* a = aggOf(t);
        if (!a) { err(DiagID::TYPE_Mismatch, impl->location(), "'impl' target must be a struct, class or enum"); continue; }
        const Type* savedSelf = curSelf_;
        curSelf_ = a->type;
        for (auto* m : impl->members) addMember(a, m);
        curSelf_ = savedSelf;
    }

    // 4. default argument values (every signature of this module is known now)
    for (auto* f : std::vector<Entity*>(prog_.functions))
        if (f->module == mod) checkParamDefaults(f);
}

// Default argument values are checked once, against the parameter type, in the callee's module.
void Checker::checkParamDefaults(Entity* fn) {
    std::vector<Param*>* params = nullptr;
    if (fn->decl && fn->decl->is(ASTNodeKind::InitDecl)) params = &fn->decl->as<InitDecl>()->params;
    else if (fn->fn) params = &fn->fn->params;
    if (!params || !fn->type) return;
    FnContext ctx;
    FnContext* saved = fn_;
    fn_ = &ctx;
    size_t ti = fn->selfMode != 0 ? 1 : 0;
    for (auto* p : *params) {
        if (p->isSelf) continue;
        if (p->defaultValue && ti < fn->type->elems.size())
            checkCoerce(p->defaultValue, fn->type->elems[ti], "default argument");
        ++ti;
    }
    fn_ = saved;
}

// Adds one member declaration (method, init, deinit) to a nominal type.
void Checker::addMember(AggInfo* a, DeclNode* m) {
    switch (m->kind()) {
    case ASTNodeKind::FnDecl:
    case ASTNodeKind::AsyncFnDecl:
    case ASTNodeKind::GeneratorFnDecl: {
        auto* fn = m->as<FnDecl>();
        if (fn->generics && !fn->generics->empty()) { unsupported(fn->location(), "generic methods"); return; }
        if (fn->isAsync || fn->isGenerator) { unsupported(fn->location(), "async / generator methods"); return; }
        Entity* e = prog_.newEntity(EntityKind::Fn, fn->name);
        e->decl = fn; e->fn = fn; e->module = curModule_; e->owner = a;
        e->isExtern = fn->isExtern;
        std::vector<const Type*> ps;
        bool first = true;
        for (auto* p : fn->params) {
            if (p->isSelf) {
                if (!first) { err(DiagID::TYPE_SelfOutsideMethod, p->location(), "'self' must be the first parameter"); continue; }
                e->selfMode = selfModeOf(p);
                const Type* st = a->type;
                if (e->selfMode == 2) st = T_.refTo(st, false);
                if (e->selfMode == 3) st = T_.refTo(st, true);
                if (p->type) st = resolveType(p->type);
                ps.push_back(st);
            } else {
                const Type* pt = p->type ? resolveType(p->type) : T_.errorTy();
                if (p->isVariadic) pt = T_.listOf(pt);
                ps.push_back(pt);
            }
            first = false;
        }
        e->isStatic = e->selfMode == 0;
        const Type* ret = fn->returnType ? resolveType(fn->returnType) : T_.voidTy();
        e->type = T_.fnType(std::move(ps), ret);
        e->linkName = fn->isExtern ? std::string(fn->linkName.empty() ? fn->name : fn->linkName)
                                   : mangle(a->type->toString(), fn->name);
        if (a->methods.count(fn->name))
            err(DiagID::SEMA_AmbiguousName, fn->location(), "method '" + std::string(fn->name) + "' is defined twice");
        a->methods[fn->name] = e;
        prog_.functions.push_back(e);
        if (a->isInstance) { e->scope = a->scope; if (fn->body) pending_.push_back({e, a}); }
        break;
    }
    case ASTNodeKind::InitDecl: {
        auto* in = m->as<InitDecl>();
        Entity* e = prog_.newEntity(EntityKind::Fn, "init");
        e->decl = in; e->module = curModule_; e->owner = a; e->isInit = true; e->isStatic = true;
        std::vector<const Type*> ps;
        for (auto* p : in->params) {
            const Type* pt = nullptr;
            if (p->type) pt = resolveType(p->type);
            else if (const FieldInfo* f = a->field(p->name)) pt = f->type;   // short form: init(x, y)
            else {
                err(DiagID::TYPE_Mismatch, p->location(),
                    "short-form init parameter '" + std::string(p->name) + "' does not match a field");
                pt = T_.errorTy();
            }
            ps.push_back(pt);
        }
        e->type = T_.fnType(std::move(ps), a->type);
        e->linkName = mangle(a->type->toString(), "init" + std::to_string(a->inits.size()));
        a->inits.push_back(e);
        prog_.functions.push_back(e);
        if (a->isInstance) { e->scope = a->scope; pending_.push_back({e, a}); }
        break;
    }
    case ASTNodeKind::DeinitDecl: {
        auto* de = m->as<DeinitDecl>();
        Entity* e = prog_.newEntity(EntityKind::Fn, "deinit");
        e->decl = de; e->module = curModule_; e->owner = a; e->selfMode = 3;
        e->type = T_.fnType({T_.refTo(a->type, true)}, T_.voidTy());
        e->linkName = mangle(a->type->toString(), "deinit");
        a->deinit = e;
        a->type->hasDeinit = true;
        prog_.functions.push_back(e);
        if (a->isInstance) { e->scope = a->scope; pending_.push_back({e, a}); }
        break;
    }
    case ASTNodeKind::FieldDecl:
        break;   // handled in resolveAgg
    case ASTNodeKind::PropDecl:
        unsupported(m->location(), "properties");
        break;
    case ASTNodeKind::OperatorDecl:
        unsupported(m->location(), "operator overloading");
        break;
    default:
        break;
    }
}

void Checker::resolveAgg(AggInfo* a) {
    if (a->resolved) return;
    a->resolved = true;
    const Type* savedSelf = curSelf_;
    curSelf_ = a->type;
    ModuleDecl* savedMod = curModule_;
    curModule_ = a->module;
    Scope* savedScope = scope_;
    scope_ = a->scope ? static_cast<Scope*>(a->scope) : &modInfo_[a->module].scope;   // the type's own module (or its type-parameter scope)
    struct Restore { Checker* c; Scope* sc; ~Restore() { c->scope_ = sc; } } restore{this, savedScope};

    if (a->decl->is(ASTNodeKind::StructDecl)) {
        auto* sd = a->decl->as<StructDecl>();
        if (sd->generics && !sd->generics->empty() && !a->isInstance) { curSelf_ = savedSelf; curModule_ = savedMod; return; }
        for (auto* m : sd->members) {
            if (!m->is(ASTNodeKind::FieldDecl)) continue;
            auto* f = m->as<FieldDecl>();
            FieldInfo fi;
            fi.name = f->name;
            fi.type = f->type ? resolveType(f->type) : T_.errorTy();
            fi.defaultValue = f->defaultValue;
            fi.isStatic = f->isStatic;
            fi.index = static_cast<uint32_t>(a->fields.size());
            for (auto& o : a->fields)
                if (o.name == fi.name) err(DiagID::SEMA_AmbiguousName, f->location(), "duplicate field '" + std::string(fi.name) + "'");
            if (f->isStatic) { unsupported(f->location(), "static fields"); continue; }
            a->fields.push_back(fi);
            a->type->memberTypes.push_back(fi.type);
        }
        for (auto* m : sd->members) addMember(a, m);
        // default field values are checked once, against the field type
        FnContext ctx;
        FnContext* savedFn = fn_;
        fn_ = &ctx;
        for (auto& f : a->fields)
            if (f.defaultValue) checkCoerce(f.defaultValue, f.type, "default value of field '" + std::string(f.name) + "'");
        fn_ = savedFn;
    } else if (a->decl->is(ASTNodeKind::EnumDecl)) {
        auto* ed = a->decl->as<EnumDecl>();
        if (ed->generics && !ed->generics->empty() && !a->isInstance) { curSelf_ = savedSelf; curModule_ = savedMod; return; }
        a->enumBase = ed->baseType ? resolveType(ed->baseType) : T_.intTy(32, true);
        int64_t next = 0;
        bool anyPayload = false;
        for (auto* v : ed->variants) {
            VariantInfo vi;
            vi.name = v->name;
            vi.index = static_cast<uint32_t>(a->variants.size());
            vi.decl = v;
            for (auto* p : v->dataFields) {
                vi.payload.push_back(p->type ? resolveType(p->type) : T_.errorTy());
                vi.payloadNames.push_back(p->name);
                a->type->memberTypes.push_back(vi.payload.back());
                anyPayload = true;
            }
            if (v->constValue) {
                int64_t c;
                if (foldInt(v->constValue, c)) next = c;
                else err(DiagID::TYPE_Mismatch, v->location(), "enum discriminant must be a compile-time integer");
            }
            vi.value = next++;
            a->variants.push_back(std::move(vi));
        }
        if (anyPayload && a->isConstEnum)
            err(DiagID::TYPE_Mismatch, ed->location(), "a 'const enum' cannot have payloads");
        for (auto* m : ed->methods) addMember(a, m);
    } else if (a->decl->is(ASTNodeKind::ClassDecl)) {
        unsupported(a->decl->location(), "classes");
    }

    curSelf_ = savedSelf;
    curModule_ = savedMod;
}

// ── bodies ────────────────────────────────────────────────────────────────────

void Checker::checkBodies(ModuleDecl* mod) {
    // module-level variables and constants (initialisers may reference each other)
    for (auto* d : mod->decls) {
        const std::string_view name = d->is(ASTNodeKind::VarDecl) ? d->as<VarDecl>()->name
                                    : d->is(ASTNodeKind::ConstDecl) ? d->as<ConstDecl>()->name : std::string_view{};
        if (name.empty()) continue;
        auto it = modInfo_[mod].scope.names.find(name);
        if (it != modInfo_[mod].scope.names.end() && it->second->decl == d) ensureGlobal(it->second);
    }

    // free functions
    for (auto& [name, e] : modInfo_[mod].scope.names) {
        if (e->kind == EntityKind::Fn && e->module == mod && !e->isGeneric && e->fn && e->fn->body)
            checkFnBody(e, nullptr);
    }
    // methods, inits and deinit of every type of this module (instances are queued separately)
    for (size_t ti = 0; ti < prog_.types_.size(); ++ti) {
        AggInfo* a = prog_.types_[ti];
        if (a->module != mod || a->isInstance) continue;
        const Type* savedSelf = curSelf_;
        curSelf_ = a->type;
        for (auto& [n, m] : a->methods)
            if (m->fn && m->fn->body) checkFnBody(m, a);
        for (auto* in : a->inits) checkFnBody(in, a);
        if (a->deinit) checkFnBody(a->deinit, a);
        curSelf_ = savedSelf;
    }
}

void Checker::checkFnBody(Entity* fn, AggInfo* owner) {
    FnContext ctx;
    ctx.fn = fn;
    ctx.selfAgg = owner;
    ctx.selfType = owner ? owner->type : nullptr;
    FnContext* savedFn = fn_;
    fn_ = &ctx;
    pushScope();

    const Type* ft = fn->type;
    ctx.returnType = ft && ft->ret ? ft->ret : T_.voidTy();

    std::vector<Param*>* params = nullptr;
    BlockStmt* body = nullptr;
    if (fn->decl->is(ASTNodeKind::FnDecl) || fn->decl->is(ASTNodeKind::AsyncFnDecl) ||
        fn->decl->is(ASTNodeKind::GeneratorFnDecl)) {
        params = &fn->fn->params; body = fn->fn->body;
    } else if (fn->decl->is(ASTNodeKind::InitDecl)) {
        params = &fn->decl->as<InitDecl>()->params; body = fn->decl->as<InitDecl>()->body;
        ctx.returnType = T_.voidTy();
    } else if (fn->decl->is(ASTNodeKind::DeinitDecl)) {
        body = fn->decl->as<DeinitDecl>()->body;
    }

    // `self`
    if (owner && (fn->selfMode != 0 || fn->isInit)) {
        const Type* st = owner->type;
        if (fn->selfMode == 2) st = T_.refTo(st, false);
        if (fn->selfMode == 3) st = T_.refTo(st, true);
        Entity* se = declareLocal("self", fn->isInit ? T_.refTo(owner->type, true) : st,
                                  fn->selfMode == 1 || fn->selfMode == 3 || fn->isInit, EntityKind::Param,
                                  fn->decl, fn->decl->location());
        se->index = 0;
        selfEntity_ = se;
    } else {
        selfEntity_ = nullptr;
    }

    if (params) {
        uint32_t idx = (owner && fn->selfMode != 0) ? 1 : 0;
        size_t typeIdx = idx;
        for (auto* p : *params) {
            if (p->isSelf) continue;
            const Type* pt = (ft && typeIdx < ft->elems.size()) ? ft->elems[typeIdx] : T_.errorTy();
            ++typeIdx;
            if (p->pattern) {
                // destructuring parameter: bind the pattern's names against the parameter value
                Entity* pe = declareLocal("", pt, false, EntityKind::Param, p, p->location());
                pe->index = idx++;
                checkPattern(p->pattern, pt, false);
                continue;
            }
            Entity* pe = declareLocal(p->name, pt, p->isMutableBorrow || true, EntityKind::Param, p, p->location());
            pe->index = idx++;
        }
    }

    if (body) {
        checkBlock(body, /*newScope=*/false);
        if (!ctx.returnType->isVoid() && !ctx.returnType->isNever() && !blockAlwaysReturns(body))
            err(DiagID::TYPE_MissingReturn, body->location(),
                "function '" + std::string(fn->name) + "' must return a value of type " +
                ctx.returnType->toString() + " on every path");
    }

    popScope();
    fn_ = savedFn;
}

} // namespace vex::sema
