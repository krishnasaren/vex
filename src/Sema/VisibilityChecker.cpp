#include "vex/Sema/VisibilityChecker.h"
#include "vex/Core/DiagnosticIDs.h"
#include <filesystem>
namespace vex {

bool VisibilityChecker::run(ModuleDecl* mod) {
    if (!mod) return true;
    for (auto* d : mod->decls) visit(static_cast<DeclNode*>(d));
    return !ctx_.diags().hasErrors();
}

namespace {
Visibility memberVisibility(DeclNode* d) {
    if (!d) return Visibility::Pub;
    switch (d->kind()) {
    case ASTNodeKind::FnDecl: case ASTNodeKind::AsyncFnDecl:
    case ASTNodeKind::GeneratorFnDecl: return d->as<FnDecl>()->vis;
    case ASTNodeKind::FieldDecl: case ASTNodeKind::StaticFieldDecl: return d->as<FieldDecl>()->vis;
    case ASTNodeKind::PropDecl: return d->as<PropDecl>()->vis;
    case ASTNodeKind::OperatorDecl: return d->as<OperatorDecl>()->vis;
    default: return Visibility::Pub;
    }
}
std::string_view memberName(DeclNode* d) {
    if (!d) return {};
    switch (d->kind()) {
    case ASTNodeKind::FnDecl: case ASTNodeKind::AsyncFnDecl:
    case ASTNodeKind::GeneratorFnDecl: return d->as<FnDecl>()->name;
    case ASTNodeKind::FieldDecl: case ASTNodeKind::StaticFieldDecl: return d->as<FieldDecl>()->name;
    case ASTNodeKind::PropDecl: return d->as<PropDecl>()->name;
    default: return {};
    }
}
DeclNode* findMember(DeclNode* owner, std::string_view name) {
    auto find = [&](const auto& members) -> DeclNode* {
        for (auto* m : members) if (memberName(m) == name) return m;
        return nullptr;
    };
    if (owner->isa<StructDecl>()) return find(owner->as<StructDecl>()->members);
    if (owner->isa<ClassDecl>()) return find(owner->as<ClassDecl>()->members);
    if (owner->isa<TraitDecl>()) return find(owner->as<TraitDecl>()->members);
    return nullptr;
}
}
void VisibilityChecker::visitIdentExpr(IdentExpr* n) {
    if (!n) return;
    if (auto* sym = ctx_.symbols().lookup(n->name); sym && !isAccessible(sym, n->location()))
        reportNotAccessible(sym, n->location());
}
void VisibilityChecker::visitMemberExpr(MemberExpr* n) {
    if (!n) return;
    ASTVisitor::visitMemberExpr(n);
    if (!n->base || !n->base->isa<IdentExpr>()) return;
    Symbol* base = ctx_.symbols().lookup(n->base->as<IdentExpr>()->name);
    if (!base || !base->decl()) return;
    if (auto* member = findMember(base->decl(), n->member)) {
        Symbol sym(SymbolKind::Variable, n->member, member, member->location());
        sym.setVisibility(memberVisibility(member));
        if (!isAccessible(&sym, n->location())) reportNotAccessible(&sym, n->location());
    }
}
void VisibilityChecker::visitCallExpr(CallExpr* n) {
    if (!n) return;
    ASTVisitor::visitCallExpr(n);
}

bool VisibilityChecker::isAccessible(Symbol* sym, SourceLocation accessLoc) {
    if (!sym) return true;
    switch (sym->visibility()) {
    case Visibility::Pub: return true;
    case Visibility::Priv:
        return sym->location().fileID() == accessLoc.fileID();
    case Visibility::Internal: {
        if (!sym->location().isValid() || !accessLoc.isValid()) return true;
        const auto& sm = ctx_.vexCtx().srcMgr();
        const auto a = std::filesystem::path(sm.getFilePath(sym->location()));
        const auto b = std::filesystem::path(sm.getFilePath(accessLoc));
        return a.parent_path() == b.parent_path();
    }
    case Visibility::Prot:
        return ctx_.currentClass != nullptr;
    case Visibility::Unspecified: return true;
    }
    return true;
}
void VisibilityChecker::reportNotAccessible(Symbol* sym, SourceLocation loc) {
    const auto id = sym->visibility() == Visibility::Priv
        ? DiagID::VIS_PrivFromOutside : DiagID::SEMA_NotPublic;
    ctx_.diags().emitSimple(id, loc,
        "'" + std::string(sym->name()) + "' is not accessible from this context");
}

} // namespace vex
