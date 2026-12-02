#include "vex/Sema/BorrowChecker.h"
#include "vex/Core/DiagnosticIDs.h"
namespace vex {
bool BorrowChecker::run(ModuleDecl* mod) { if (!mod) return false; visit(static_cast<ASTNode*>(mod)); return !ctx_.diags().hasErrors(); }
void BorrowChecker::visitFnDecl(FnDecl* n) { movedVars_.clear(); borrowedVars_.clear(); mutBorrowedVars_.clear(); if (n && n->body) visit(static_cast<StmtNode*>(n->body)); }
void BorrowChecker::visitBlockStmt(BlockStmt* n) { if (!n) return; for (auto* s:n->stmts) visit(static_cast<StmtNode*>(s)); if (n->trailingExpr) visit(static_cast<ExprNode*>(n->trailingExpr)); clearScope(); }
void BorrowChecker::visitVarDeclStmt(VarDeclStmt* n) { if (!n) return; for (auto& b:n->bindings) { if (b.initializer) visit(static_cast<ExprNode*>(b.initializer)); } }
void BorrowChecker::visitAssignExpr(AssignExpr* n) { if (!n) return; if (n->target && n->target->isa<IdentExpr>()) { auto name=n->target->as<IdentExpr>()->name; if (mutBorrowedVars_.count(std::string(name))) ctx_.diags().emitSimple(DiagID::BORROW_MutBorrowWhileBorrowed,n->location(),"cannot assign while mutably borrowed"); movedVars_.erase(std::string(name)); } visit(static_cast<ExprNode*>(n->value)); }
void BorrowChecker::visitCallExpr(CallExpr* n) { if (!n) return; visit(static_cast<ExprNode*>(n->callee)); for (auto& a:n->args) visit(static_cast<ExprNode*>(a.value)); }
void BorrowChecker::visitReturnStmt(ReturnStmt* n) { if (n && n->value) visit(static_cast<ExprNode*>(n->value)); }
void BorrowChecker::markMoved(std::string_view name, SourceLocation loc) { auto key=std::string(name); if (borrowedVars_.count(key)||mutBorrowedVars_.count(key)) ctx_.diags().emitSimple(DiagID::BORROW_MovedWhileBorrowed,loc,"cannot move a borrowed value"); if (!movedVars_.insert(key).second) ctx_.diags().emitSimple(DiagID::BORROW_DoubleMove,loc,"value moved more than once"); }
void BorrowChecker::checkNotMoved(std::string_view name, SourceLocation loc) { if (movedVars_.count(std::string(name))) ctx_.diags().emitSimple(DiagID::BORROW_UseAfterMove,loc,"use of moved value"); }
void BorrowChecker::checkBorrowCompatibility(std::string_view name, bool mut, SourceLocation loc) { auto key=std::string(name); if (mut && (borrowedVars_.count(key)||mutBorrowedVars_.count(key))) ctx_.diags().emitSimple(DiagID::BORROW_MutBorrowWhileBorrowed,loc,"cannot mutably borrow an already borrowed value"); else if (!mut && mutBorrowedVars_.count(key)) ctx_.diags().emitSimple(DiagID::BORROW_SharedWhileMutBorrowed,loc,"cannot shared-borrow a mutably borrowed value"); if (mut) mutBorrowedVars_.insert(key); else borrowedVars_.insert(key); }
void BorrowChecker::clearScope() { borrowedVars_.clear(); mutBorrowedVars_.clear(); }
} // namespace vex
