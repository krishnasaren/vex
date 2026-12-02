#include "vex/Sema/LifetimeAnalysis.h"
#include "vex/AST/Expr.h"
#include "vex/Core/DiagnosticIDs.h"
#include <algorithm>
namespace vex {
bool LifetimeAnalysis::analyze(FnDecl* fn) {
    lifetimes_.clear(); if (!fn || !fn->body) return true;
    auto cfg=ControlFlowGraph::build(fn); if (!cfg) return false;
    for (auto& node:cfg->nodes()) for (auto* stmt:node->stmts) if (stmt&&stmt->isa<VarDeclStmt>()) for (auto& b:stmt->as<VarDeclStmt>()->bindings) if (!b.isDiscard) {
        auto& life=lifetimes_[std::string(b.name)]; life.beginCFGNode=node->id; life.endCFGNode=node->id; life.liveAtReturn=false;
    }
    for (auto& node:cfg->nodes()) for (auto* stmt:node->stmts) if (stmt&&stmt->isa<ExprStmt>()) {
        auto* e=stmt->as<ExprStmt>()->expr; if (e&&e->isa<IdentExpr>()) { auto it=lifetimes_.find(std::string(e->as<IdentExpr>()->name)); if(it!=lifetimes_.end()) it->second.endCFGNode=std::max(it->second.endCFGNode,node->id); }
    }
    for (auto& [name,life]:lifetimes_) life.liveAtReturn=life.endCFGNode==cfg->exit()->id;
    return true;
}
const Lifetime* LifetimeAnalysis::lifetime(std::string_view name) const { auto it=lifetimes_.find(std::string(name)); return it==lifetimes_.end()?nullptr:&it->second; }
bool LifetimeAnalysis::checkBorrowValid(std::string_view borrow, std::string_view referent, SourceLocation loc) {
    auto* b=lifetime(borrow); auto* r=lifetime(referent); if(!b||!r) return true;
    if (b->endCFGNode>r->endCFGNode || (b->liveAtReturn&&!r->liveAtReturn)) { ctx_.diags().emitSimple(DiagID::BORROW_BorrowOutlivesOwner,loc,"borrow outlives its referent"); return false; }
    return true;
}
}
