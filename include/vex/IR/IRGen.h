#pragma once
// ============================================================================
// vex/IR/IRGen.h
// Translates type-checked AST into VexIR.
// ============================================================================

#include "vex/IR/VexIR.h"
#include "vex/IR/LoweringContext.h"
#include "vex/AST/Decl.h"
#include "vex/AST/Stmt.h"
#include "vex/AST/Expr.h"
#include "vex/Core/DiagnosticEngine.h"
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace vex {

class IRGen {
public:
    IRGen(DiagnosticEngine& diags)
        : diags_(diags) {}

    // Entry point: generate IR for a full module
    std::unique_ptr<IRModule> generate(ModuleDecl* mod);

private:
    DiagnosticEngine& diags_;
    LoweringContext   ctx_;
    // External ABI names collected from imported and local @extern declarations.
    // The source-level/module-level name is replaced at call lowering time.
    std::unordered_map<std::string, std::string> externSymbols_;
    void collectExternSymbols(ModuleDecl* mod,
                              std::unordered_set<ModuleDecl*>& visited);

    // ── Top-level declarations ────────────────────────────────────────────────
    void lowerTopLevelDecl(DeclNode* decl);
    void lowerFnDecl(FnDecl* fn);
    void lowerStructDecl(StructDecl* decl);
    void lowerClassDecl(ClassDecl* decl);
    void lowerEnumDecl(EnumDecl* decl);
    void lowerImplDecl(ImplDecl* decl);
    void lowerGlobalVarDecl(VarDecl* decl);
    void lowerConstDecl(ConstDecl* decl);

    // ── Statements ───────────────────────────────────────────────────────────
    void lowerBlock(BlockStmt* block);
    void lowerStmt(StmtNode* stmt);
    void lowerVarDeclStmt(VarDeclStmt* stmt);
    void lowerIfStmt(IfStmt* stmt);
    void lowerWhileStmt(WhileStmt* stmt);
    void lowerDoWhileStmt(DoWhileStmt* stmt);
    void lowerForStmt(ForStmt* stmt);
    void lowerForCStmt(ForCStmt* stmt);
    void lowerLoopStmt(LoopStmt* stmt);
    void lowerReturnStmt(ReturnStmt* stmt);
    void lowerDeferStmt(DeferStmt* stmt);
    void lowerMatchStmt(MatchStmt* stmt);
    void lowerUseLetStmt(UseLetStmt* stmt);
    void lowerTryCatchStmt(TryCatchStmt* stmt);
    void lowerSelectStmt(SelectStmt* stmt);
    void lowerLabeledStmt(LabeledStmt* stmt);

    // ── Expressions ──────────────────────────────────────────────────────────
    IRValue* lowerExpr(ExprNode* expr);
};

} // namespace vex
