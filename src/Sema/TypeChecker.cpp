// src/Sema/TypeChecker.cpp
#include "vex/Sema/TypeChecker.h"
#include "vex/AST/Decl.h"
#include "vex/AST/Expr.h"
#include "vex/AST/Stmt.h"
#include "vex/AST/Type.h"
#include "vex/Core/DiagnosticIDs.h"
#include <unordered_map>

namespace vex {
static std::string typeSpelling(TypeNode* t) {
    if (!t) return {};
    if (t->isa<NamedType>()) return std::string(t->as<NamedType>()->name);
    if (t->isa<QualifiedType>()) { auto* q=t->as<QualifiedType>(); return q->segments.empty()?std::string{}:std::string(q->segments.back()); }
    if (t->isa<NullableType>()) return typeSpelling(t->as<NullableType>()->inner)+"?";
    return {};
}

bool TypeChecker::run(ModuleDecl* mod) {
    if (!mod) return false;
    for (auto* d : mod->decls) visit(static_cast<DeclNode*>(d));
    return !ctx_.diags().hasErrors();
}

// ── Declarations ──────────────────────────────────────────────────────────────

void TypeChecker::visitFnDecl(FnDecl* n) {
    checkFunctionBody(n);
}

void TypeChecker::visitStructDecl(StructDecl* n) {
    for (auto* m : n->members) visit(static_cast<DeclNode*>(m));
}

void TypeChecker::visitClassDecl(ClassDecl* n) {
    for (auto* m : n->members) visit(static_cast<DeclNode*>(m));
}

void TypeChecker::visitEnumDecl(EnumDecl*) { /* variants are leaf nodes */ }

void TypeChecker::visitImplDecl(ImplDecl* n) {
    for (auto* m : n->members) visit(static_cast<DeclNode*>(m));
}

// ── Statements ────────────────────────────────────────────────────────────────

void TypeChecker::visitVarDeclStmt(VarDeclStmt* n) {
    for (auto& b : n->bindings) {
        if (b.type && b.initializer && b.initializer->isa<IntLitExpr>())
            b.initializer->as<IntLitExpr>()->contextualType = b.type;
        TypeNode* initTy = b.initializer ? inferType(b.initializer) : nullptr;
        if (b.type && b.initializer && b.initializer->isa<IntLitExpr>())
            initTy = b.type;
        if (b.type && initTy && !isCompatible(b.type, initTy)) {
            ctx_.diags().emitSimple(DiagID::TYPE_Mismatch, b.loc,
                "type mismatch in variable binding");
        }
    }
}

void TypeChecker::visitReturnStmt(ReturnStmt* n) {
    if (n->value) inferType(n->value);
}

void TypeChecker::visitIfStmt(IfStmt* n) {
    for (auto& br : n->branches) {
        if (br.condition) inferType(br.condition);
        if (br.body)      visit(static_cast<StmtNode*>(br.body));
    }
    if (n->elseBranch) visit(static_cast<StmtNode*>(n->elseBranch));
}

void TypeChecker::visitWhileStmt(WhileStmt* n) {
    if (n->condition) inferType(n->condition);
    if (n->body)      visit(static_cast<StmtNode*>(n->body));
}

void TypeChecker::visitForStmt(ForStmt* n) {
    if (n->iterable) inferType(n->iterable);
    if (n->body)     visit(static_cast<StmtNode*>(n->body));
}

// ── Type inference ────────────────────────────────────────────────────────────

TypeNode* TypeChecker::inferType(ExprNode* e) {
    if (!e) return nullptr;
    switch (e->kind()) {
    case ASTNodeKind::IntLitExpr: {
        auto* lit = static_cast<IntLitExpr*>(e);
        switch (lit->suffix) {
        case IntSuffix::i8: return makeNamedType("i8");
        case IntSuffix::i16: return makeNamedType("i16");
        case IntSuffix::i32: return makeNamedType("i32");
        case IntSuffix::i128: return makeNamedType("i128");
        case IntSuffix::u8: return makeNamedType("u8");
        case IntSuffix::u16: return makeNamedType("u16");
        case IntSuffix::u32: return makeNamedType("u32");
        case IntSuffix::u64: case IntSuffix::u: return makeNamedType("u64");
        case IntSuffix::u128: return makeNamedType("u128");
        default: return makeNamedType("i64");
        }
    }
    case ASTNodeKind::FloatLitExpr:  return makeNamedType("f64");
    case ASTNodeKind::StringLitExpr: return makeNamedType("str");
    case ASTNodeKind::BoolLitExpr:   return makeNamedType("bool");
    case ASTNodeKind::CharLitExpr:   return makeNamedType("char");
    case ASTNodeKind::NullLitExpr:   return nullptr;
    case ASTNodeKind::IdentExpr: {
        auto* sym=ctx_.symbols().lookup(static_cast<IdentExpr*>(e)->name);
        if (!sym) { ctx_.diags().emitSimple(DiagID::SEMA_UndefinedName,e->location(),"undefined name '"+std::string(static_cast<IdentExpr*>(e)->name)+"'"); return nullptr; }
        if (sym->type()) return sym->type();
        if (sym->decl() && sym->decl()->isa<VarDecl>()) return sym->decl()->as<VarDecl>()->type;
        if (sym->decl() && sym->decl()->isa<ConstDecl>()) return sym->decl()->as<ConstDecl>()->type;
        return nullptr;
    }
    case ASTNodeKind::BinaryExpr:    return inferBinaryType(static_cast<BinaryExpr*>(e));
    case ASTNodeKind::CallExpr:      return inferCallType(static_cast<CallExpr*>(e));
    case ASTNodeKind::MemberExpr:    return inferMemberType(static_cast<MemberExpr*>(e));
    case ASTNodeKind::UnaryExpr:     return inferType(static_cast<UnaryExpr*>(e)->operand);
    case ASTNodeKind::AssignExpr: {
        auto* ae = static_cast<AssignExpr*>(e);
        TypeNode* lt = inferType(ae->target);
        TypeNode* rt = inferType(ae->value);
        if (lt && rt && !isCompatible(lt, rt))
            ctx_.diags().emitSimple(DiagID::TYPE_Mismatch, e->location(),
                "type mismatch in assignment");
        return lt;
    }
    case ASTNodeKind::IndexExpr: {
        auto* ie = static_cast<IndexExpr*>(e);
        inferType(ie->base); inferType(ie->index);
        return nullptr;
    }
    case ASTNodeKind::IfExpr: {
        auto* ife = static_cast<IfExpr*>(e);
        inferType(ife->condition);
        TypeNode* tt = inferType(ife->thenBranch);
        TypeNode* et = inferType(ife->elseBranch);
        return tt ? tt : et;
    }
    default: return nullptr;
    }
}

TypeNode* TypeChecker::inferBinaryType(BinaryExpr* e) {
    TypeNode* lt = inferType(e->left);
    TypeNode* rt = inferType(e->right);
    if (lt && rt && !isCompatible(lt, rt))
        ctx_.diags().emitSimple(DiagID::TYPE_Mismatch, e->location(),
            "type mismatch in binary expression");
    // Comparison operators → bool
    switch (e->op) {
    case TokenKind::Eq: case TokenKind::NotEq:
    case TokenKind::Less: case TokenKind::LessEq:
    case TokenKind::Greater: case TokenKind::GreaterEq:
    case TokenKind::AmpAmp: case TokenKind::PipePipe:
        return makeNamedType("bool");
    default: return lt ? lt : rt;
    }
}

TypeNode* TypeChecker::inferCallType(CallExpr* e) {
    TypeNode* calleeTy=inferType(e->callee);
    for (auto& arg : e->args) inferType(arg.value);
    if (e->callee && e->callee->isa<IdentExpr>()) {
        auto* sym=ctx_.symbols().lookup(e->callee->as<IdentExpr>()->name);
        if (sym && sym->decl() && sym->decl()->isa<FnDecl>()) return sym->decl()->as<FnDecl>()->returnType;
    }
    if (e->callee && e->callee->isa<MemberExpr>()) {
        auto* member = e->callee->as<MemberExpr>();
        if (member->base && member->base->isa<IdentExpr>()) {
            if (auto* module = ctx_.moduleForAlias(member->base->as<IdentExpr>()->name)) {
                for (auto* decl : module->decls)
                    if (decl && decl->isa<FnDecl>() && decl->as<FnDecl>()->name == member->member)
                        return decl->as<FnDecl>()->returnType;
            }
        }
    }
    if (calleeTy && calleeTy->isa<FnType>()) return calleeTy->as<FnType>()->returnType;
    return nullptr;
}

TypeNode* TypeChecker::inferMemberType(MemberExpr* e) {
    if (e && e->base && e->base->isa<IdentExpr>()) {
        if (auto* module = ctx_.moduleForAlias(e->base->as<IdentExpr>()->name)) {
            for (auto* decl : module->decls)
                if (decl && decl->isa<FnDecl>() && decl->as<FnDecl>()->name == e->member)
                    return decl->as<FnDecl>()->returnType;
        }
    }
    inferType(e ? e->base : nullptr);
    return nullptr;
}

// ── Compatibility ─────────────────────────────────────────────────────────────

bool TypeChecker::isAssignable(TypeNode* from, TypeNode* to) {
    return isCompatible(from, to);
}

bool TypeChecker::isCompatible(TypeNode* a, TypeNode* b) {
    if (!a || !b) return true;  // unknown = permissive
    if (a == b)   return true;  // same node = same type
    if (typeSpelling(a)==typeSpelling(b) && !typeSpelling(a).empty()) return true;
    if (a->isa<NullableType>() && typeSpelling(a->as<NullableType>()->inner)==typeSpelling(b)) return false;
    const auto x=typeSpelling(a), y=typeSpelling(b);
    const bool integer=x=="i8"||x=="i16"||x=="i32"||x=="i64"||x=="i128"||
                       x=="int8"||x=="int16"||x=="int32"||x=="int64"||x=="int128"||
                       x=="u8"||x=="u16"||x=="u32"||x=="u64"||x=="u128"||
                       x=="uint8"||x=="uint16"||x=="uint32"||x=="uint64"||x=="uint128";
    if (integer && (y=="i64"||y=="int64"||y=="u64"||y=="uint64"||y=="f64"||y=="float64")) return true;
    if ((x=="f32"||x=="float32"||x=="i32"||x=="int32"||x=="u32"||x=="uint32") &&
        (y=="f64"||y=="float64")) return true;
    return false;
}

// ── Helpers ───────────────────────────────────────────────────────────────────

static std::unordered_map<std::string, TypeNode*> s_builtinTypeCache;
TypeNode* TypeChecker::makeNamedType(std::string_view name) {
    std::string key(name);
    auto it = s_builtinTypeCache.find(key);
    if (it != s_builtinTypeCache.end()) return it->second;
    auto* n = ctx_.astCtx().make<NamedType>(SourceLocation{}); n->name = name;
    s_builtinTypeCache[key] = n;
    return n;
}

TypeNode* TypeChecker::makeNullableType(TypeNode* inner) {
    return ctx_.astCtx().make<NullableType>(SourceLocation{}, inner);
}

void TypeChecker::checkFunctionBody(FnDecl* fn) {
    if (!fn->body) return;
    visit(static_cast<StmtNode*>(fn->body));
}

} // namespace vex
