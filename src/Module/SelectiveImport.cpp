#include "vex/Module/SelectiveImport.h"
#include "vex/Core/DiagnosticIDs.h"
namespace vex {
namespace {
SymbolKind kindFor(const DeclNode* decl) {
    switch (decl->kind()) {
    case ASTNodeKind::FnDecl: case ASTNodeKind::AsyncFnDecl:
    case ASTNodeKind::GeneratorFnDecl: return SymbolKind::Function;
    case ASTNodeKind::StructDecl: return SymbolKind::Struct;
    case ASTNodeKind::ClassDecl: return SymbolKind::Class;
    case ASTNodeKind::EnumDecl: return SymbolKind::Enum;
    case ASTNodeKind::TraitDecl: return SymbolKind::Trait;
    case ASTNodeKind::InterfaceDecl: return SymbolKind::Interface;
    case ASTNodeKind::ConstDecl: return SymbolKind::Constant;
    case ASTNodeKind::TypeAliasDecl: return SymbolKind::TypeAlias;
    case ASTNodeKind::DistinctDecl: return SymbolKind::Distinct;
    default: return SymbolKind::Variable;
    }
}
std::string_view nameFor(const DeclNode* decl) {
    switch (decl->kind()) {
    case ASTNodeKind::FnDecl: case ASTNodeKind::AsyncFnDecl:
    case ASTNodeKind::GeneratorFnDecl: return decl->as<FnDecl>()->name;
    case ASTNodeKind::StructDecl: return decl->as<StructDecl>()->name;
    case ASTNodeKind::ClassDecl: return decl->as<ClassDecl>()->name;
    case ASTNodeKind::EnumDecl: return decl->as<EnumDecl>()->name;
    case ASTNodeKind::TraitDecl: return decl->as<TraitDecl>()->name;
    case ASTNodeKind::InterfaceDecl: return decl->as<InterfaceDecl>()->name;
    case ASTNodeKind::ConstDecl: return decl->as<ConstDecl>()->name;
    case ASTNodeKind::TypeAliasDecl: return decl->as<TypeAliasDecl>()->name;
    case ASTNodeKind::DistinctDecl: return decl->as<DistinctDecl>()->name;
    default: return {};
    }
}
}
bool SelectiveImport::process(ImportDecl* decl, ModuleDecl* importedMod) {
    if (!decl || !importedMod) return false;
    if (decl->isOpenImport) return processWildcard(decl, importedMod);
    if (decl->selectiveItems.empty()) return processAliased(decl, importedMod);
    bool ok = true;
    for (const auto& item : decl->selectiveItems) {
        if (item.isWildcard) ok = processWildcard(decl, importedMod) && ok;
        else if (auto* sym = resolveExport(importedMod, item.originalName)) {
            const std::string_view alias = item.localName.empty() ? item.originalName : item.localName;
            importSymbol(sym, alias); delete sym;
        } else ok = false;
    }
    return ok;
}
bool SelectiveImport::processWildcard(ImportDecl*, ModuleDecl* importedMod) {
    bool ok = true;
    for (DeclNode* decl : importedMod->decls) {
        const auto name = nameFor(decl); if (name.empty()) continue;
        if (auto* sym = resolveExport(importedMod, name)) { importSymbol(sym, name); delete sym; }
        else ok = false;
    }
    return ok;
}
bool SelectiveImport::processAliased(ImportDecl* decl, ModuleDecl* importedMod) {
    const std::string_view name = decl->alias.empty()
        ? (decl->pathSegments.empty() ? std::string_view{} : decl->pathSegments.back())
        : decl->alias;
    // A module alias is represented by the module declaration itself; the
    // normal name resolver handles its member access after imports resolve.
    for (DeclNode* d : importedMod->decls)
        if (nameFor(d) == name) { auto* sym = resolveExport(importedMod, name); if (!sym) return false; importSymbol(sym, name); delete sym; return true; }
    ctx_.diags().emitSimple(DiagID::SEMA_UndefinedName, decl->location(),
                            "module does not export '" + std::string(name) + "'");
    return false;
}
Symbol* SelectiveImport::resolveExport(ModuleDecl* mod, std::string_view name) {
    for (DeclNode* decl : mod->decls) {
        if (nameFor(decl) != name) continue;
        auto* sym = new Symbol(kindFor(decl), name, decl, decl->location());
        return sym;
    }
    ctx_.diags().emitSimple(DiagID::SEMA_UndefinedName, mod->location(),
                            "module does not export '" + std::string(name) + "'");
    return nullptr;
}
void SelectiveImport::importSymbol(Symbol* sym, std::string_view alias) {
    if (!sym || alias.empty()) return;
    if (!ctx_.symbols().define(sym->kind(), alias, sym->decl(), sym->location()))
        ctx_.diags().emitSimple(DiagID::SEMA_SelectiveConflict, sym->location(),
                                "selective import conflicts with existing name '" + std::string(alias) + "'");
}
} // namespace vex
