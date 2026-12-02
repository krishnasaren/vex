#include "vex/Sema/MoveChecker.h"
#include "vex/Core/DiagnosticIDs.h"
namespace vex {
bool MoveChecker::run(ModuleDecl* mod) { if (!mod) return false; visit(static_cast<ASTNode*>(mod)); return !ctx_.diags().hasErrors(); }
void MoveChecker::visitFnDecl(FnDecl* n) { moved_.clear(); copyable_.clear(); if (n&&n->body) visit(static_cast<StmtNode*>(n->body)); }
void MoveChecker::visitBlockStmt(BlockStmt* n) { if (!n) return; for (auto* s:n->stmts) visit(static_cast<StmtNode*>(s)); if (n->trailingExpr) visit(static_cast<ExprNode*>(n->trailingExpr)); }
void MoveChecker::visitVarDeclStmt(VarDeclStmt* n) { if (!n) return; for (auto& b:n->bindings) { if (b.initializer) { visit(static_cast<ExprNode*>(b.initializer)); if (b.initializer->isa<IdentExpr>()) { auto name=b.initializer->as<IdentExpr>()->name; if (!copyable_.count(std::string(name))) markMoved(name); } } } }
void MoveChecker::visitAssignExpr(AssignExpr* n) { if (!n) return; visit(static_cast<ExprNode*>(n->value)); if (n->target&&n->target->isa<IdentExpr>()) moved_.erase(std::string(n->target->as<IdentExpr>()->name)); }
void MoveChecker::visitCallExpr(CallExpr* n) { if (!n) return; visit(static_cast<ExprNode*>(n->callee)); for (auto& a:n->args) { visit(static_cast<ExprNode*>(a.value)); if (a.value&&a.value->isa<IdentExpr>()) { auto name=a.value->as<IdentExpr>()->name; if (!copyable_.count(std::string(name))) markMoved(name); } } }
void MoveChecker::visitReturnStmt(ReturnStmt* n) { if (n&&n->value) { visit(static_cast<ExprNode*>(n->value)); if (n->value->isa<IdentExpr>()) markMoved(n->value->as<IdentExpr>()->name); } }
bool MoveChecker::isCopyable(TypeNode* t) const { if (!t||!t->isa<NamedType>()) return false; auto n=t->as<NamedType>()->name; return n=="bool"||n=="char"||n=="i8"||n=="i16"||n=="i32"||n=="i64"||n=="i128"||n=="int8"||n=="int16"||n=="int32"||n=="int64"||n=="int128"||n=="u8"||n=="u16"||n=="u32"||n=="u64"||n=="u128"||n=="uint8"||n=="uint16"||n=="uint32"||n=="uint64"||n=="uint128"||n=="f32"||n=="f64"||n=="float32"||n=="float64"; }
void MoveChecker::checkUse(std::string_view name, SourceLocation loc) { if (moved_.count(std::string(name))) ctx_.diags().emitSimple(DiagID::SEMA_UseAfterMove,loc,"use of moved value '"+std::string(name)+"'"); }
void MoveChecker::markMoved(std::string_view name) { moved_.insert(std::string(name)); }
}
