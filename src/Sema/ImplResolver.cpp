#include "vex/Sema/ImplResolver.h"
#include "vex/Core/DiagnosticIDs.h"
#include "vex/AST/Type.h"
#include <string>
namespace vex {
static std::string typeKey(TypeNode* t) {
    if (!t) return {};
    if (t->isa<NamedType>()) return std::string(t->as<NamedType>()->name);
    if (t->isa<QualifiedType>()) { auto* q=t->as<QualifiedType>(); return q->segments.empty()?std::string{}:std::string(q->segments.back()); }
    return {};
}
void ImplResolver::registerImpl(ImplDecl* impl) {
    if (!impl || !impl->forType) return;
    auto key=typeKey(impl->forType); if (!key.empty()) implMap_[std::move(key)].push_back(impl);
}
FnDecl* ImplResolver::resolveMethod(TypeNode* receiver, std::string_view method,
    const std::vector<TypeNode*>& args, SourceLocation loc) {
    auto it=implMap_.find(typeKey(receiver)); if (it==implMap_.end()) return nullptr;
    FnDecl* result=nullptr;
    for (auto* impl:it->second) for (auto* member:impl->members) {
        if (!member || !member->isa<FnDecl>()) continue;
        auto* fn=member->as<FnDecl>(); if (fn->name!=method || !methodMatches(fn,args)) continue;
        if (result) { ctx_.diags().emitSimple(DiagID::TYPE_AmbiguousOverload,loc,"ambiguous method '"+std::string(method)+"'"); return nullptr; }
        result=fn;
    }
    return result;
}
FnDecl* ImplResolver::resolveTraitMethod(TypeNode* receiver, TraitDecl* trait, std::string_view method,
    const std::vector<TypeNode*>& args, SourceLocation loc) {
    if (!trait) return nullptr; if (auto* fn=resolveMethod(receiver,method,args,loc)) return fn;
    for (auto* member:trait->members) if (member && member->isa<FnDecl>()) { auto* fn=member->as<FnDecl>(); if (fn->name==method && methodMatches(fn,args)) return fn; }
    ctx_.diags().emitSimple(DiagID::TYPE_TraitNotImplemented,loc,"method '"+std::string(method)+"' is not implemented for this type"); return nullptr;
}
bool ImplResolver::methodMatches(FnDecl* fn, const std::vector<TypeNode*>& args) {
    if (!fn) return false; size_t first=!fn->params.empty() && fn->params.front()->isSelf ? 1 : 0;
    if (fn->params.size()-first!=args.size()) return false;
    for (size_t i=0;i<args.size();++i) if (fn->params[first+i]->type && args[i] && typeKey(fn->params[first+i]->type)!=typeKey(args[i])) return false;
    return true;
}
}
