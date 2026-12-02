#include "vex/Sema/LivenessAnalysis.h"
#include "vex/AST/Expr.h"
namespace vex {
static void exprUses(ExprNode* e, LivenessInfo& out) {
    if (!e) return;
    if (e->isa<IdentExpr>()) { out.use.insert(std::string(e->as<IdentExpr>()->name)); return; }
    if (e->isa<BinaryExpr>()) { auto* n=e->as<BinaryExpr>(); exprUses(n->left,out); exprUses(n->right,out); return; }
    if (e->isa<UnaryExpr>()) { exprUses(e->as<UnaryExpr>()->operand,out); return; }
    if (e->isa<AssignExpr>()) { auto* n=e->as<AssignExpr>(); if (n->target && n->target->isa<IdentExpr>()) out.def.insert(std::string(n->target->as<IdentExpr>()->name)); exprUses(n->value,out); return; }
    if (e->isa<CallExpr>()) { auto* n=e->as<CallExpr>(); exprUses(n->callee,out); for (auto& a:n->args) exprUses(a.value,out); return; }
    if (e->isa<MemberExpr>()) { exprUses(e->as<MemberExpr>()->base,out); return; }
    if (e->isa<IndexExpr>()) { auto* n=e->as<IndexExpr>(); exprUses(n->base,out); exprUses(n->index,out); }
}
void LivenessAnalysis::run(ControlFlowGraph& cfg, std::vector<LivenessInfo>& out) {
    out.assign(cfg.nodes().size(), {});
    for (auto& n:cfg.nodes()) computeDefUse(n.get(),out[n->id]);
    bool changed=true;
    while (changed) { changed=false;
        for (auto it=cfg.nodes().rbegin();it!=cfg.nodes().rend();++it) { auto* n=it->get(); auto& info=out[n->id];
            std::unordered_set<std::string> nextOut; for (auto s:n->successors) nextOut.insert(out[s].liveIn.begin(),out[s].liveIn.end());
            auto nextIn=info.use; for (const auto& name:nextOut) if (!info.def.count(name)) nextIn.insert(name);
            if (nextOut!=info.liveOut || nextIn!=info.liveIn) { info.liveOut=std::move(nextOut); info.liveIn=std::move(nextIn); changed=true; }
        }
    }
}
void LivenessAnalysis::computeDefUse(CFGNode* node, LivenessInfo& info) {
    if (!node) return;
    for (auto* stmt:node->stmts) { if (!stmt) continue;
        if (stmt->isa<VarDeclStmt>()) { for (auto& b:stmt->as<VarDeclStmt>()->bindings) { if (!b.isDiscard) info.def.insert(std::string(b.name)); exprUses(b.initializer,info); } }
        else if (stmt->isa<ExprStmt>()) exprUses(stmt->as<ExprStmt>()->expr,info);
        else if (stmt->isa<ReturnStmt>()) exprUses(stmt->as<ReturnStmt>()->value,info);
    }
    for (const auto& name:info.def) info.use.erase(name);
}
}
