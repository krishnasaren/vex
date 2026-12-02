#include "vex/Sema/DecoratorProcessor.h"
#include "vex/Core/DiagnosticIDs.h"
#include "vex/AST/Expr.h"
namespace vex {
namespace {
std::vector<Decorator*>* decorators(DeclNode* d) {
    switch (d->kind()) {
    case ASTNodeKind::FnDecl: case ASTNodeKind::AsyncFnDecl:
    case ASTNodeKind::GeneratorFnDecl: return &d->as<FnDecl>()->decorators;
    case ASTNodeKind::StructDecl: return &d->as<StructDecl>()->decorators;
    case ASTNodeKind::ClassDecl: return &d->as<ClassDecl>()->decorators;
    case ASTNodeKind::EnumDecl: return &d->as<EnumDecl>()->decorators;
    case ASTNodeKind::TraitDecl: return &d->as<TraitDecl>()->decorators;
    case ASTNodeKind::InterfaceDecl: return &d->as<InterfaceDecl>()->decorators;
    default: return nullptr;
    }
}
std::string_view argString(Decorator* d) {
    if (d->args.empty() || !d->args.front()) return {};
    if (d->args.front()->isa<StringLitExpr>()) return d->args.front()->as<StringLitExpr>()->value;
    if (d->args.front()->isa<IdentExpr>()) return d->args.front()->as<IdentExpr>()->name;
    return {};
}
}
bool DecoratorProcessor::run(ModuleDecl* mod) {
    if (!mod) return true;
    bool ok = true;
    for (auto* d : mod->decls) ok = processDecl(d) && ok;
    return ok && !ctx_.diags().hasErrors();
}
bool DecoratorProcessor::processDecl(DeclNode* decl) {
    if (!decl) return true;
    auto* list = decorators(decl); if (!list) return true;
    bool ok = true;
    for (Decorator* d : *list) {
        const auto n = d->name;
        if (n == "inline") ok = processInline(decl->isa<FnDecl>() ? decl->as<FnDecl>() : nullptr) && ok;
        else if (n == "noinline") ok = processNoInline(decl->isa<FnDecl>() ? decl->as<FnDecl>() : nullptr) && ok;
        else if (n == "extern") ok = processExtern(decl->isa<FnDecl>() ? decl->as<FnDecl>() : nullptr) && ok;
        else if (n == "test") ok = processTest(decl->isa<FnDecl>() ? decl->as<FnDecl>() : nullptr) && ok;
        else if (n == "deprecated") ok = processDeprecated(decl) && ok;
        else if (n == "cold") ok = processCold(decl->isa<FnDecl>() ? decl->as<FnDecl>() : nullptr) && ok;
        else if (n == "hot") ok = processHot(decl->isa<FnDecl>() ? decl->as<FnDecl>() : nullptr) && ok;
        else if (n == "noreturn") ok = processNoReturn(decl->isa<FnDecl>() ? decl->as<FnDecl>() : nullptr) && ok;
        else if (n == "unsafe") ok = processUnsafe(decl->isa<FnDecl>() ? decl->as<FnDecl>() : nullptr) && ok;
        else if (n == "export") ok = processExport(decl) && ok;
        else if (n == "link") ok = processLink(decl) && ok;
        else if (n == "repr" && decl->isa<StructDecl>()) ok = processRepr(decl->as<StructDecl>(), argString(d)) && ok;
        else if (n == "derive" || n == "pure" || n == "override" || n == "packed" || n == "align") continue;
        else { ctx_.diags().emitSimple(DiagID::PARSE_InvalidDecl, d->location(), "unknown decorator '@" + std::string(n) + "'"); ok = false; }
    }
    return ok;
}
bool DecoratorProcessor::processInline(FnDecl* fn) { if (!fn) return false; fn->isInline = true; fn->isNoInline = false; return true; }
bool DecoratorProcessor::processNoInline(FnDecl* fn) { if (!fn) return false; fn->isNoInline = true; fn->isInline = false; return true; }
bool DecoratorProcessor::processExtern(FnDecl* fn) {
    if (!fn) return false;
    fn->isExtern = true;
    fn->body = nullptr;
    fn->isAbstract = true;
    // Preserve the ABI symbol supplied by @extern("symbol").  The function
    // remains declaration-only; the linker must resolve this symbol from the
    // runtime or an explicitly configured external-linking artifact.
    for (auto* decorator : fn->decorators) {
        if (decorator && decorator->name == "extern") {
            fn->linkName = ctx_.astCtx().intern(argString(decorator));
            break;
        }
    }
    return !fn->linkName.empty();
}
bool DecoratorProcessor::processTest(FnDecl* fn) { if (!fn) return false; fn->isTest = true; return true; }
bool DecoratorProcessor::processDeprecated(DeclNode*) { return true; }
bool DecoratorProcessor::processCold(FnDecl* fn) { if (!fn) return false; fn->isCold = true; return true; }
bool DecoratorProcessor::processHot(FnDecl* fn) { if (!fn) return false; fn->isHot = true; return true; }
bool DecoratorProcessor::processNoReturn(FnDecl* fn) { if (!fn) return false; fn->isNoReturn = true; return true; }
bool DecoratorProcessor::processUnsafe(FnDecl* fn) { if (!fn) return false; fn->isUnsafe = true; return true; }
bool DecoratorProcessor::processExport(DeclNode* decl) { return decl != nullptr; }
bool DecoratorProcessor::processLink(DeclNode* decl) {
    if (!decl || !decl->isa<FnDecl>()) return false;
    auto* fn = decl->as<FnDecl>();
    for (auto* d : fn->decorators) if (d->name == "link") { fn->linkName = ctx_.astCtx().intern(argString(d)); break; }
    return !fn->linkName.empty();
}
bool DecoratorProcessor::processRepr(StructDecl* s, std::string_view arg) {
    if (!s) return false;
    if (arg == "C" || arg == "packed") { s->isPacked = arg == "packed"; return true; }
    return !arg.empty();
}
} // namespace vex
