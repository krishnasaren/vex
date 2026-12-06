#include <algorithm>

#include "vex/Sema/TraitSolver.h"
#include "vex/Core/DiagnosticIDs.h"
#include "vex/AST/Type.h"
namespace vex {
static std::string key(TypeNode* t) { if (!t) return {}; if (t->isa<NamedType>()) return std::string(t->as<NamedType>()->name); if (t->isa<QualifiedType>()) { auto* q=t->as<QualifiedType>(); return q->segments.empty()?std::string{}:std::string(q->segments.back()); } return {}; }
bool TraitSolver::checkImpl(ImplDecl* impl) { if (!impl||!impl->ofTrait) return true; if (std::find(impls_.begin(),impls_.end(),impl)==impls_.end()) impls_.push_back(impl); auto* tr=ctx_.symbols().lookup(key(impl->ofTrait)); auto* trait=tr&&tr->decl()&&tr->decl()->isa<TraitDecl>()?tr->decl()->as<TraitDecl>():nullptr; if (!trait) return true; bool ok=true; for(auto* m:trait->members) if(m&&m->isa<FnDecl>()) ok=checkMethodPresent(impl,m->as<FnDecl>())&&ok; return ok; }
bool TraitSolver::satisfies(TypeNode* t, TraitDecl* tr, SourceLocation loc) { for(auto* impl:impsFor(t)) if(key(impl->ofTrait)==std::string(tr?tr->name:"")) return checkImpl(impl); ctx_.diags().emitSimple(DiagID::TYPE_TraitNotImplemented,loc,"type does not implement trait"); return false; }
std::vector<ImplDecl*> TraitSolver::impsFor(TypeNode* t) { std::vector<ImplDecl*> out; for(auto* i:impls_) if(i&&key(i->forType)==key(t)) out.push_back(i); return out; }
FnDecl* TraitSolver::lookupMethod(TypeNode* t, std::string_view name, const std::vector<TypeNode*>& args) { for(auto* i:impsFor(t)) for(auto* m:i->members) if(m&&m->isa<FnDecl>()) { auto* f=m->as<FnDecl>(); if(f->name!=name||f->params.size()!=args.size()) continue; bool ok=true; for(size_t n=0;n<args.size();++n) if(f->params[n]->type&&args[n]&&key(f->params[n]->type)!=key(args[n])) ok=false; if(ok)return f; } return nullptr; }
bool TraitSolver::checkMethodPresent(ImplDecl* impl, FnDecl* required) { for(auto* m:impl->members) if(m&&m->isa<FnDecl>()&&m->as<FnDecl>()->name==required->name) return checkSignatureMatch(m->as<FnDecl>(),required); ctx_.diags().emitSimple(DiagID::TYPE_TraitNotImplemented,required->location(),"required trait method is missing"); return false; }
bool TraitSolver::checkSignatureMatch(FnDecl* a, FnDecl* b) { if(!a||!b||a->params.size()!=b->params.size()) return false; for(size_t i=0;i<a->params.size();++i) if(a->params[i]->type&&b->params[i]->type&&key(a->params[i]->type)!=key(b->params[i]->type)) return false; return key(a->returnType)==key(b->returnType); }
}
