// src/Sema/NameResolver.cpp
#include "vex/Sema/NameResolver.h"
#include "vex/AST/Decl.h"
#include "vex/AST/Expr.h"
#include "vex/AST/Stmt.h"
#include "vex/Core/DiagnosticIDs.h"

namespace vex {

static Symbol* defineVisible(SemaContext& ctx, SymbolKind kind,
                             std::string_view name, DeclNode* decl,
                             SourceLocation loc, Visibility vis = Visibility::Pub) {
    Symbol* sym = ctx.symbols().define(kind, name, decl, loc);
    if (sym) sym->setVisibility(vis);
    return sym;
}

// ── Helpers ───────────────────────────────────────────────────────────────────

void NameResolver::defineBuiltinType(std::string_view name) {
    defineVisible(ctx_, SymbolKind::Builtin, name, nullptr, {});
}

void NameResolver::defineBuiltins() {
    // Built-in constructors
    for (auto n : {"Ok", "Err", "Some", "None", "true", "false"})
        defineVisible(ctx_, SymbolKind::Builtin, n, nullptr, {});
    for (auto n : {"i8","i16","i32","i64","i128",
                   "int8","int16","int32","int64","int128",
                   "u8","u16","u32","u64","u128",
                   "uint8","uint16","uint32","uint64","uint128",
                   "f32","f64","float32","float64","bool","str","char","void","never",
                   "uint","int","usize","isize","byte","rune","any","string"})
        defineBuiltinType(n);
}

// ── Entry points ──────────────────────────────────────────────────────────────

bool NameResolver::run(ModuleDecl* mod) {
    collectingPhase_ = true;
    defineBuiltins();
    collectDecls(mod);
    collectingPhase_ = false;
    resolveUses(mod);
    return !ctx_.diags().hasErrors();
}

void NameResolver::collectDecls(ModuleDecl* mod) {
    if (!mod) return;
    visit(static_cast<DeclNode*>(mod));
}

void NameResolver::resolveUses(ModuleDecl* mod) {
    if (!mod) return;
    visit(static_cast<DeclNode*>(mod));
}

// ── Declarations (via ASTVisitor overrides) ───────────────────────────────────

void NameResolver::visitModuleDecl(ModuleDecl* n) {
    if (collectingPhase_) {
        for (auto* i : n->imports) visit(static_cast<DeclNode*>(i));
        for (auto* d : n->decls) visit(static_cast<DeclNode*>(d));
    } else {
        for (auto* i : n->imports) visit(static_cast<DeclNode*>(i));
        for (auto* d : n->decls)   visit(static_cast<DeclNode*>(d));
    }
}

void NameResolver::visitImportDecl(ImportDecl* n) {
    if (!n || n->alias.empty() || !n->resolvedModule) return;
    moduleAliases_[std::string(n->alias)] = n->resolvedModule;
    ctx_.bindModuleAlias(n->alias, n->resolvedModule);

    if (!collectingPhase_ || (!n->isOpenImport && n->selectiveItems.empty())) return;
    auto importOne = [&](std::string_view original, std::string_view local) {
        for (auto* decl : n->resolvedModule->decls) {
            if (!decl) continue;
            std::string_view name;
            SymbolKind kind = SymbolKind::Function;
            if (decl->isa<FnDecl>()) name = decl->as<FnDecl>()->name;
            else if (decl->isa<StructDecl>()) { name = decl->as<StructDecl>()->name; kind = SymbolKind::Struct; }
            else if (decl->isa<ClassDecl>()) { name = decl->as<ClassDecl>()->name; kind = SymbolKind::Class; }
            else if (decl->isa<EnumDecl>()) { name = decl->as<EnumDecl>()->name; kind = SymbolKind::Enum; }
            else if (decl->isa<ConstDecl>()) { name = decl->as<ConstDecl>()->name; kind = SymbolKind::Constant; }
            else continue;
            if (name == original) {
                defineVisible(ctx_, kind, local.empty() ? name : local,
                              decl, decl->location());
                return;
            }
        }
        ctx_.diags().emitSimple(DiagID::SEMA_UndefinedName, n->location(),
                                "module has no exported name '" + std::string(original) + "'");
    };
    if (n->isOpenImport) {
        for (auto* decl : n->resolvedModule->decls)
            if (decl && decl->isa<FnDecl>())
                importOne(decl->as<FnDecl>()->name, decl->as<FnDecl>()->name);
    } else {
        for (const auto& item : n->selectiveItems)
            importOne(item.originalName, item.localName);
    }
}

void NameResolver::visitFnDecl(FnDecl* n) {
    if (collectingPhase_) {
        defineVisible(ctx_, SymbolKind::Function, n->name, n, n->location(), n->vis);
        return;
    }
    ctx_.symbols().pushScope(Scope::Kind::Function);
    for (auto* p : n->params)
        ctx_.symbols().define(SymbolKind::Parameter, p->name, p, p->location());
    if (n->body) visit(static_cast<StmtNode*>(n->body));
    ctx_.symbols().popScope();
}

void NameResolver::visitStructDecl(StructDecl* n) {
    if (collectingPhase_) {
        defineVisible(ctx_, SymbolKind::Struct, n->name, n, n->location(), n->vis);
        return;
    }
    ctx_.symbols().pushScope(Scope::Kind::Struct);
    for (auto* m : n->members) visit(static_cast<DeclNode*>(m));
    ctx_.symbols().popScope();
}

void NameResolver::visitClassDecl(ClassDecl* n) {
    if (collectingPhase_) {
        defineVisible(ctx_, SymbolKind::Class, n->name, n, n->location(), n->vis);
        return;
    }
    ctx_.symbols().pushScope(Scope::Kind::Struct);
    for (auto* m : n->members) visit(static_cast<DeclNode*>(m));
    ctx_.symbols().popScope();
}

void NameResolver::visitEnumDecl(EnumDecl* n) {
    if (collectingPhase_) {
        defineVisible(ctx_, SymbolKind::Enum, n->name, n, n->location(), n->vis);
        for (auto* v : n->variants)
            defineVisible(ctx_, SymbolKind::EnumVariant, v->name, v, v->location(), Visibility::Pub);
    }
}

void NameResolver::visitTraitDecl(TraitDecl* n) {
    if (collectingPhase_)
        defineVisible(ctx_, SymbolKind::Trait, n->name, n, n->location(), n->vis);
}

void NameResolver::visitInterfaceDecl(InterfaceDecl* n) {
    if (collectingPhase_)
        defineVisible(ctx_, SymbolKind::Interface, n->name, n, n->location(), n->vis);
}

void NameResolver::visitImplDecl(ImplDecl* n) {
    if (!collectingPhase_) {
        ctx_.symbols().pushScope(Scope::Kind::Struct);
        for (auto* m : n->members) visit(static_cast<DeclNode*>(m));
        ctx_.symbols().popScope();
    }
}

void NameResolver::visitVarDecl(VarDecl* n) {
    if (collectingPhase_)
        defineVisible(ctx_, SymbolKind::Variable, n->name, n, n->location(), n->vis);
}

void NameResolver::visitConstDecl(ConstDecl* n) {
    if (collectingPhase_)
        defineVisible(ctx_, SymbolKind::Constant, n->name, n, n->location(), n->vis);
    else if (n->value)
        visit(static_cast<ExprNode*>(n->value));
}

// ── Statements ────────────────────────────────────────────────────────────────

void NameResolver::visitBlockStmt(BlockStmt* n) {
    if (collectingPhase_) return;
    ctx_.symbols().pushScope(Scope::Kind::Block);
    for (auto* s : n->stmts)       visit(static_cast<StmtNode*>(s));
    if (n->trailingExpr)            visit(static_cast<ExprNode*>(n->trailingExpr));
    ctx_.symbols().popScope();
}

void NameResolver::visitVarDeclStmt(VarDeclStmt* n) {
    if (collectingPhase_) return;
    for (auto& b : n->bindings) {
        if (b.initializer) visit(static_cast<ExprNode*>(b.initializer));
        if (!b.isDiscard)
            defineVisible(ctx_, SymbolKind::Variable, b.name, nullptr, b.loc, Visibility::Priv);
    }
}

void NameResolver::visitForStmt(ForStmt* n) {
    if (collectingPhase_) return;
    ctx_.symbols().pushScope(Scope::Kind::Loop);
    if (!n->valueVar.empty())
        ctx_.symbols().define(SymbolKind::Variable, n->valueVar, nullptr, n->location());
    if (n->iterable)  visit(static_cast<ExprNode*>(n->iterable));
    if (n->body)      visit(static_cast<StmtNode*>(n->body));
    ctx_.symbols().popScope();
}

// ── Expressions ───────────────────────────────────────────────────────────────

void NameResolver::visitLambdaExpr(LambdaExpr* n) {
    if (collectingPhase_) return;
    ctx_.symbols().pushScope(Scope::Kind::Function);
    for (const auto& p : n->params)
        ctx_.symbols().define(SymbolKind::Parameter, p.name, nullptr, p.loc);
    if (n->bodyExpr)   visit(static_cast<ExprNode*>(n->bodyExpr));
    if (n->bodyBlock)  visit(static_cast<StmtNode*>(n->bodyBlock));
    ctx_.symbols().popScope();
}

void NameResolver::visitIdentExpr(IdentExpr* n) {
    if (collectingPhase_) return;
    Symbol* sym = ctx_.symbols().lookup(n->name);
    if (!sym) {
        ctx_.diags().emitSimple(
            DiagID::SEMA_UndefinedName, n->location(),
            "use of undeclared identifier '" + std::string(n->name) + "'");
    } // sym found — resolve in TypeChecker pass
}

void NameResolver::visitMemberExpr(MemberExpr* n) {
    if (collectingPhase_ || !n || !n->base) return;
    if (n->base->isa<IdentExpr>() &&
        moduleAliases_.find(std::string(n->base->as<IdentExpr>()->name)) != moduleAliases_.end()) {
        auto* module = moduleAliases_[std::string(n->base->as<IdentExpr>()->name)];
        bool found = false;
        for (auto* decl : module->decls) {
            if (decl && decl->isa<FnDecl>() && decl->as<FnDecl>()->name == n->member) {
                found = true;
                break;
            }
        }
        if (!found)
            ctx_.diags().emitSimple(DiagID::SEMA_UndefinedName, n->location(),
                                    "module has no exported member '" + std::string(n->member) + "'");
        return;
    }
    visit(n->base);
}

} // namespace vex
