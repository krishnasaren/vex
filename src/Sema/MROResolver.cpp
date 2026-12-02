#include "vex/Sema/MROResolver.h"
#include "vex/AST/Type.h"
#include "vex/Core/DiagnosticIDs.h"
#include <algorithm>

namespace vex {

static ClassDecl* superclass(SemaContext& ctx, ClassDecl* cls) {
    if (!cls || !cls->superClass || !cls->superClass->is(ASTNodeKind::NamedType)) return nullptr;
    auto* name = static_cast<NamedType*>(cls->superClass);
    Symbol* symbol = ctx.symbols().lookup(name->name);
    if (!symbol || symbol->kind() != SymbolKind::Class) return nullptr;
    return static_cast<ClassDecl*>(symbol->decl());
}

bool MROResolver::computeMRO(ClassDecl* cls) {
    if (!cls) return false;
    if (cache_.count(cls)) return true;
    // The current AST stores a superclass as a type reference but does not
    // retain its resolved ClassDecl.  Build the valid single-inheritance MRO
    // now; multi-class trait composition is handled by TraitSolver.
    auto& result = cache_[cls];
    result.push_back(cls);
    if (auto* base = superclass(ctx_, cls)) {
        if (base == cls || !computeMRO(base)) {
            ctx_.diags().emitSimple(DiagID::SEMA_CircularImport,
                                     cls->location(), "cyclic class inheritance");
            return false;
        }
        const auto& baseMRO = cache_[base];
        result.insert(result.end(), baseMRO.begin(), baseMRO.end());
    }
    return true;
}

const std::vector<ClassDecl*>& MROResolver::getMRO(ClassDecl* c) {
    computeMRO(c);
    return cache_[c];
}

FnDecl* MROResolver::lookupMethod(ClassDecl* cls, std::string_view name) {
    for (ClassDecl* c : getMRO(cls)) {
        for (DeclNode* member : c->members) {
            if (member && member->is(ASTNodeKind::FnDecl) &&
                static_cast<FnDecl*>(member)->name == name)
                return static_cast<FnDecl*>(member);
        }
    }
    return nullptr;
}

FieldDecl* MROResolver::lookupField(ClassDecl* cls, std::string_view name) {
    for (ClassDecl* c : getMRO(cls)) {
        for (DeclNode* member : c->members) {
            if (member && member->is(ASTNodeKind::FieldDecl) &&
                static_cast<FieldDecl*>(member)->name == name)
                return static_cast<FieldDecl*>(member);
        }
    }
    return nullptr;
}

bool MROResolver::c3Merge(std::vector<std::vector<ClassDecl*>>& lists,
                          std::vector<ClassDecl*>& result) {
    while (true) {
        bool any = false;
        for (auto& list : lists) if (!list.empty()) { any = true; break; }
        if (!any) return true;
        ClassDecl* candidate = nullptr;
        for (auto& list : lists) {
            if (list.empty()) continue;
            ClassDecl* head = list.front();
            bool inTail = false;
            for (auto& other : lists)
                if (std::find(other.begin() + (other.empty() ? 0 : 1), other.end(), head) != other.end())
                    inTail = true;
            if (!inTail) { candidate = head; break; }
        }
        if (!candidate) return false;
        result.push_back(candidate);
        for (auto& list : lists)
            if (!list.empty() && list.front() == candidate) list.erase(list.begin());
    }
}

} // namespace vex
