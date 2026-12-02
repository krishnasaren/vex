#include "vex/Sema/ControlFlowGraph.h"
#include "vex/AST/Decl.h"
#include <algorithm>
#include <climits>
#include <functional>

namespace vex {

CFGNode* ControlFlowGraph::newNode() {
    auto node = std::make_unique<CFGNode>();
    node->id = static_cast<uint32_t>(nodes_.size());
    CFGNode* raw = node.get();
    nodes_.push_back(std::move(node));
    return raw;
}

std::unique_ptr<ControlFlowGraph> ControlFlowGraph::build(FnDecl* fn) {
    auto cfg = std::make_unique<ControlFlowGraph>();
    cfg->entry_ = cfg->newNode();
    cfg->entry_->isEntry = true;
    cfg->exit_ = cfg->newNode();
    cfg->exit_->isExit = true;
    if (fn && fn->body) cfg->buildFrom(fn->body, cfg->entry_, cfg->exit_, cfg->exit_);
    if (cfg->entry_->successors.empty()) {
        cfg->entry_->successors.push_back(cfg->exit_->id);
        cfg->exit_->predecessors.push_back(cfg->entry_->id);
    }
    cfg->computeDominators();
    return cfg;
}

void ControlFlowGraph::dfs(std::function<void(CFGNode*)> fn) const {
    if (!entry_ || !fn) return;
    std::vector<bool> seen(nodes_.size());
    std::function<void(CFGNode*)> visit = [&](CFGNode* node) {
        if (!node || seen[node->id]) return;
        seen[node->id] = true;
        fn(node);
        for (uint32_t id : node->successors) visit(nodes_[id].get());
    };
    visit(entry_);
}

void ControlFlowGraph::computeDominators() {
    idom_.assign(nodes_.size(), UINT32_MAX);
    if (!entry_) return;
    idom_[entry_->id] = entry_->id;
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto& holder : nodes_) {
            CFGNode* node = holder.get();
            if (node == entry_) continue;
            uint32_t candidate = UINT32_MAX;
            for (uint32_t pred : node->predecessors) {
                if (idom_[pred] != UINT32_MAX) { candidate = pred; break; }
            }
            if (candidate == UINT32_MAX) continue;
            for (uint32_t pred : node->predecessors) {
                if (pred == candidate || idom_[pred] == UINT32_MAX) continue;
                uint32_t a = candidate, b = pred;
                while (a != b && a != UINT32_MAX && b != UINT32_MAX) {
                    if (a > b) a = idom_[a]; else b = idom_[b];
                }
                if (a != UINT32_MAX) candidate = a;
            }
            if (idom_[node->id] != candidate) {
                idom_[node->id] = candidate;
                changed = true;
            }
        }
    }
}

bool ControlFlowGraph::dominates(uint32_t a, uint32_t b) const {
    if (a >= idom_.size() || b >= idom_.size() || idom_[b] == UINT32_MAX) return false;
    while (b != a) {
        if (b == idom_[b]) return false;
        b = idom_[b];
    }
    return true;
}

void ControlFlowGraph::buildFrom(StmtNode* stmt, CFGNode* current,
                                 CFGNode* breakTarget, CFGNode* continueTarget) {
    if (!stmt || !current) return;
    current->stmts.push_back(stmt);
    auto connect = [](CFGNode* from, CFGNode* to) {
        if (!from || !to) return;
        if (std::find(from->successors.begin(), from->successors.end(), to->id) == from->successors.end())
            from->successors.push_back(to->id);
        if (std::find(to->predecessors.begin(), to->predecessors.end(), from->id) == to->predecessors.end())
            to->predecessors.push_back(from->id);
    };
    switch (stmt->kind()) {
    case ASTNodeKind::BlockStmt: {
        auto* block = static_cast<BlockStmt*>(stmt);
        for (auto* child : block->stmts) buildFrom(child, current, breakTarget, continueTarget);
        break;
    }
    case ASTNodeKind::IfStmt: {
        auto* node = static_cast<IfStmt*>(stmt);
        CFGNode* merge = newNode();
        for (auto& branch : node->branches) {
            CFGNode* body = newNode(); connect(current, body);
            buildFrom(branch.body, body, breakTarget, continueTarget);
            connect(body, merge);
        }
        if (node->elseBranch) {
            CFGNode* body = newNode(); connect(current, body);
            buildFrom(node->elseBranch, body, breakTarget, continueTarget);
            connect(body, merge);
        } else connect(current, merge);
        break;
    }
    case ASTNodeKind::WhileStmt:
    case ASTNodeKind::DoWhileStmt:
    case ASTNodeKind::ForStmt:
    case ASTNodeKind::ForRangeStmt:
    case ASTNodeKind::ForCStmt:
    case ASTNodeKind::LoopStmt: {
        CFGNode* body = newNode();
        CFGNode* after = newNode();
        connect(current, body);
        if (stmt->kind() == ASTNodeKind::WhileStmt)
            buildFrom(static_cast<WhileStmt*>(stmt)->body, body, after, current);
        else if (stmt->kind() == ASTNodeKind::DoWhileStmt)
            buildFrom(static_cast<DoWhileStmt*>(stmt)->body, body, after, current);
        else if (stmt->kind() == ASTNodeKind::ForStmt || stmt->kind() == ASTNodeKind::ForRangeStmt)
            buildFrom(static_cast<ForStmt*>(stmt)->body, body, after, current);
        else if (stmt->kind() == ASTNodeKind::ForCStmt)
            buildFrom(static_cast<ForCStmt*>(stmt)->body, body, after, current);
        else buildFrom(static_cast<LoopStmt*>(stmt)->body, body, after, current);
        connect(body, current);
        connect(current, after);
        break;
    }
    case ASTNodeKind::ReturnStmt:
        connect(current, exit_);
        break;
    case ASTNodeKind::StopStmt:
        connect(current, breakTarget);
        break;
    case ASTNodeKind::SkipStmt:
        connect(current, continueTarget);
        break;
    default:
        break;
    }
}

} // namespace vex
