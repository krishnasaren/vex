// src/IR/IRGen.cpp
// ============================================================================
// vex/IR/IRGen.cpp
// Translates the type-checked AST into VexIR (a high-level SSA IR).
// The IRGen visits each ModuleDecl and emits IRFunction objects.
// ============================================================================

#include "vex/IR/IRGen.h"
#include "vex/IR/IRModule.h"
#include "vex/IR/IRFunction.h"
#include "vex/IR/IRBlock.h"
#include "vex/IR/IRInstr.h"
#include "vex/IR/IRType.h"
#include "vex/IR/IRValue.h"
#include "vex/IR/LoweringContext.h"
#include "vex/AST/Decl.h"
#include "vex/AST/Stmt.h"
#include "vex/AST/Expr.h"
#include "vex/Core/Assert.h"
#include "vex/Core/DiagnosticEngine.h"

namespace vex {

// ── IRGen ─────────────────────────────────────────────────────────────────────

std::unique_ptr<IRModule> IRGen::generate(ModuleDecl* mod) {
    VEX_ASSERT(mod != nullptr, "IRGen::generate() called with null ModuleDecl");

    auto irMod = std::make_unique<IRModule>(mod->name);
    ctx_.setModule(irMod.get());

    externSymbols_.clear();
    std::unordered_set<ModuleDecl*> visited;
    collectExternSymbols(mod, visited);

    for (auto* decl : mod->decls) {
        if (auto* fn = decl && decl->isa<FnDecl>()
                         ? decl->as<FnDecl>() : nullptr) {
            if (fn->isExtern && !fn->linkName.empty())
                externSymbols_[std::string(fn->name)] = std::string(fn->linkName);
        }
    }

    for (auto* decl : mod->decls) {
        if (!decl) continue;
        lowerTopLevelDecl(decl);
        if (diags_.shouldAbort()) break;
    }

    return irMod;
}


void IRGen::collectExternSymbols(
    ModuleDecl* mod,
    std::unordered_set<ModuleDecl*>& visited)
{
    if (!mod || !visited.insert(mod).second)
        return;

    for (auto* decl : mod->decls) {
        auto* fn = decl && decl->isa<FnDecl>()
            ? decl->as<FnDecl>()
            : nullptr;

        if (!fn || !fn->isExtern || fn->linkName.empty())
            continue;

        const std::string sourceName(fn->name);
        const std::string linkName(fn->linkName);

        // Preserve the source-level name -> ABI symbol mapping.
        externSymbols_[sourceName] = linkName;

        // Create a correctly typed external declaration in VEX IR.
        // LLVMEmitter will use this signature when generating calls.
        IRModule* irModule = ctx_.module();
        if (!irModule)
            continue;

        IRFunction* irFn = irModule->findFunction(linkName);

        if (!irFn) {
            irFn = irModule->createFunction(linkName);
            irFn->setReturnType(fn->returnType);

            for (auto* param : fn->params) {
                if (!param)
                    continue;

                irFn->addParam(param->name, param->type);
            }
        }
    }

    for (auto* import : mod->imports) {
        if (!import || !import->resolvedModule)
            continue;

        const std::string alias(import->alias);

        if (!alias.empty()) {
            for (auto* decl : import->resolvedModule->decls) {
                auto* fn = decl && decl->isa<FnDecl>()
                    ? decl->as<FnDecl>()
                    : nullptr;

                if (!fn || !fn->isExtern || fn->linkName.empty())
                    continue;

                externSymbols_[
                    alias + "__" + std::string(fn->name)
                ] = std::string(fn->linkName);
            }
        }

        collectExternSymbols(import->resolvedModule, visited);
    }
}


void IRGen::lowerTopLevelDecl(DeclNode* decl) {
    switch (decl->kind()) {
        case ASTNodeKind::FnDecl:
        case ASTNodeKind::AsyncFnDecl:
        case ASTNodeKind::GeneratorFnDecl:
            lowerFnDecl(static_cast<FnDecl*>(decl));
            break;
        case ASTNodeKind::StructDecl:
            lowerStructDecl(static_cast<StructDecl*>(decl));
            break;
        case ASTNodeKind::ClassDecl:
            lowerClassDecl(static_cast<ClassDecl*>(decl));
            break;
        case ASTNodeKind::EnumDecl:
            lowerEnumDecl(static_cast<EnumDecl*>(decl));
            break;
        case ASTNodeKind::ImplDecl:
            lowerImplDecl(static_cast<ImplDecl*>(decl));
            break;
        case ASTNodeKind::VarDecl:
            lowerGlobalVarDecl(static_cast<VarDecl*>(decl));
            break;
        case ASTNodeKind::ConstDecl:
            lowerConstDecl(static_cast<ConstDecl*>(decl));
            break;
        default:
            // Type aliases, distinct types, imports etc. handled by sema
            break;
    }
}

void IRGen::lowerFnDecl(FnDecl* fn) {
    if (!fn->body) return; // abstract/extern — no body

    auto* irFn = ctx_.module()->createFunction(fn->name);
    irFn->setReturnType(fn->returnType);
    irFn->setAsync(fn->isAsync);
    irFn->setGenerator(fn->isGenerator);

    // Entry block
    auto* entry = irFn->createBlock("entry");
    ctx_.setCurrentFunction(irFn);
    ctx_.setCurrentBlock(entry);

    // Emit parameters
    for (auto* param : fn->params) {
        if (!param) continue;
        auto* val = irFn->addParam(param->name, param->type);
        ctx_.defineLocal(param->name, val);
    }

    // Lower body
    lowerBlock(fn->body);

    // Ensure terminator
    if (!ctx_.currentBlock()->hasTerminator())
        ctx_.emit<IRReturnInstr>(nullptr);

    ctx_.setCurrentFunction(nullptr);
}

void IRGen::lowerStructDecl(StructDecl* decl) {
    ctx_.module()->declareType(decl->name);
    for (auto* member : decl->members) {
        if (!member) continue;
        if (member->is(ASTNodeKind::FnDecl))
            lowerFnDecl(static_cast<FnDecl*>(member));
    }
}

void IRGen::lowerClassDecl(ClassDecl* decl) {
    ctx_.module()->declareType(decl->name);
    for (auto* member : decl->members) {
        if (!member) continue;
        if (member->is(ASTNodeKind::FnDecl))
            lowerFnDecl(static_cast<FnDecl*>(member));
    }
}

void IRGen::lowerEnumDecl(EnumDecl* decl) {
    ctx_.module()->declareType(decl->name);
    for (auto* method : decl->methods) {
        if (method) lowerFnDecl(method);
    }
}

void IRGen::lowerImplDecl(ImplDecl* decl) {
    for (auto* member : decl->members) {
        if (!member) continue;
        if (member->is(ASTNodeKind::FnDecl))
            lowerFnDecl(static_cast<FnDecl*>(member));
    }
}

void IRGen::lowerGlobalVarDecl(VarDecl* decl) {
    auto* global = ctx_.module()->createGlobal(decl->name, decl->isMutable);
    if (decl->initializer) {
        auto* initVal = lowerExpr(decl->initializer);
        global->setInitializer(initVal);
    }
}

void IRGen::lowerConstDecl(ConstDecl* decl) {
    auto* global = ctx_.module()->createGlobal(decl->name, /*mutable=*/false);
    if (decl->value) {
        auto* initVal = lowerExpr(decl->value);
        global->setInitializer(initVal);
    }
}

// ── Statement lowering ────────────────────────────────────────────────────────

void IRGen::lowerBlock(BlockStmt* block) {
    if (!block) return;
    for (auto* stmt : block->stmts) {
        if (!stmt) continue;
        lowerStmt(stmt);
        if (diags_.shouldAbort()) return;
    }
    if (block->trailingExpr)
        lowerExpr(block->trailingExpr);
}

void IRGen::lowerStmt(StmtNode* stmt) {
    switch (stmt->kind()) {
        case ASTNodeKind::VarDeclStmt:
            lowerVarDeclStmt(static_cast<VarDeclStmt*>(stmt));
            break;
        case ASTNodeKind::ExprStmt:
            lowerExpr(static_cast<ExprStmt*>(stmt)->expr);
            break;
        case ASTNodeKind::BlockStmt:
            lowerBlock(static_cast<BlockStmt*>(stmt));
            break;
        case ASTNodeKind::IfStmt:
            lowerIfStmt(static_cast<IfStmt*>(stmt));
            break;
        case ASTNodeKind::WhileStmt:
            lowerWhileStmt(static_cast<WhileStmt*>(stmt));
            break;
        case ASTNodeKind::DoWhileStmt:
            lowerDoWhileStmt(static_cast<DoWhileStmt*>(stmt));
            break;
        case ASTNodeKind::ForStmt:
            lowerForStmt(static_cast<ForStmt*>(stmt));
            break;
        case ASTNodeKind::ForRangeStmt:
            lowerForStmt(static_cast<ForStmt*>(stmt));
            break;
        case ASTNodeKind::ForCStmt:
            lowerForCStmt(static_cast<ForCStmt*>(stmt));
            break;
        case ASTNodeKind::LoopStmt:
            lowerLoopStmt(static_cast<LoopStmt*>(stmt));
            break;
        case ASTNodeKind::ReturnStmt:
            lowerReturnStmt(static_cast<ReturnStmt*>(stmt));
            break;
        case ASTNodeKind::SkipStmt:
            ctx_.emitContinue();
            break;
        case ASTNodeKind::StopStmt:
            ctx_.emitBreak();
            break;
        case ASTNodeKind::DeferStmt:
            lowerDeferStmt(static_cast<DeferStmt*>(stmt));
            break;
        case ASTNodeKind::UnsafeStmt:
            lowerBlock(static_cast<UnsafeStmt*>(stmt)->body);
            break;
        case ASTNodeKind::MatchStmt:
            lowerMatchStmt(static_cast<MatchStmt*>(stmt));
            break;
        case ASTNodeKind::UseLetStmt:
            lowerUseLetStmt(static_cast<UseLetStmt*>(stmt));
            break;
        case ASTNodeKind::TryCatchStmt:
            lowerTryCatchStmt(static_cast<TryCatchStmt*>(stmt));
            break;
        case ASTNodeKind::SelectStmt:
            lowerSelectStmt(static_cast<SelectStmt*>(stmt));
            break;
        case ASTNodeKind::LabeledStmt:
            lowerLabeledStmt(static_cast<LabeledStmt*>(stmt));
            break;
        default:
            // Stmts handled by later lowering passes (defer, select, etc.)
            break;
    }
}

void IRGen::lowerVarDeclStmt(VarDeclStmt* stmt) {
    for (auto& binding : stmt->bindings) {
        IRValue* initVal = nullptr;
        if (binding.initializer)
            initVal = lowerExpr(binding.initializer);
        auto* alloca = ctx_.emit<IRAllocaInstr>(binding.name, binding.type);
        if (initVal && binding.type && initVal->kind() == IRValueKind::Instruction) {
            if (auto* literal = dynamic_cast<IRIntConstInstr*>(initVal))
                literal->setContextualType(binding.type);
        }
        if (initVal)
            ctx_.emit<IRStoreInstr>(alloca, initVal);
        ctx_.defineLocal(binding.name, alloca);
    }
}

void IRGen::lowerIfStmt(IfStmt* stmt) {
    auto* fn   = ctx_.currentFunction();
    auto* merge = fn->createBlock("if.merge");

    for (size_t i = 0; i < stmt->branches.size(); ++i) {
        auto& branch = stmt->branches[i];
        auto* condVal = lowerExpr(branch.condition);

        auto* thenBB  = fn->createBlock("if.then");
        auto* nextBB  = (i + 1 < stmt->branches.size() || stmt->elseBranch)
                          ? fn->createBlock("if.elif")
                          : merge;

        ctx_.emit<IRCondBrInstr>(condVal, thenBB, nextBB);

        ctx_.setCurrentBlock(thenBB);
        lowerBlock(branch.body);
        if (!ctx_.currentBlock()->hasTerminator())
            ctx_.emit<IRBrInstr>(merge);

        ctx_.setCurrentBlock(nextBB);
    }

    if (stmt->elseBranch) {
        lowerBlock(stmt->elseBranch);
        if (!ctx_.currentBlock()->hasTerminator())
            ctx_.emit<IRBrInstr>(merge);
        ctx_.setCurrentBlock(merge);
    } else {
        // nextBB is already merge in the last iteration
    }
}

void IRGen::lowerWhileStmt(WhileStmt* stmt) {
    auto* fn    = ctx_.currentFunction();
    auto* condBB = fn->createBlock("while.cond");
    auto* bodyBB = fn->createBlock("while.body");
    auto* exitBB = fn->createBlock("while.exit");

    ctx_.emit<IRBrInstr>(condBB);
    ctx_.setCurrentBlock(condBB);

    auto* condVal = lowerExpr(stmt->condition);
    ctx_.emit<IRCondBrInstr>(condVal, bodyBB, exitBB);

    ctx_.setCurrentBlock(bodyBB);
    ctx_.pushLoop(condBB, exitBB);
    lowerBlock(stmt->body);
    ctx_.popLoop();
    if (!ctx_.currentBlock()->hasTerminator())
        ctx_.emit<IRBrInstr>(condBB);

    ctx_.setCurrentBlock(exitBB);
}

void IRGen::lowerDoWhileStmt(DoWhileStmt* stmt) {
    auto* fn = ctx_.currentFunction();
    auto* bodyBB = fn->createBlock("do.body");
    auto* condBB = fn->createBlock("do.cond");
    auto* exitBB = fn->createBlock("do.exit");
    ctx_.emit<IRBrInstr>(bodyBB);
    ctx_.setCurrentBlock(bodyBB);
    ctx_.pushLoop(condBB, exitBB);
    lowerBlock(stmt->body);
    ctx_.popLoop();
    if (!ctx_.currentBlock()->hasTerminator()) ctx_.emit<IRBrInstr>(condBB);
    ctx_.setCurrentBlock(condBB);
    auto* cond = lowerExpr(stmt->condition);
    ctx_.emit<IRCondBrInstr>(cond, bodyBB, exitBB);
    ctx_.setCurrentBlock(exitBB);
}

void IRGen::lowerForCStmt(ForCStmt* stmt) {
    auto* fn = ctx_.currentFunction();
    if (stmt->init) lowerStmt(stmt->init);
    auto* condBB = fn->createBlock("forc.cond");
    auto* bodyBB = fn->createBlock("forc.body");
    auto* stepBB = fn->createBlock("forc.step");
    auto* exitBB = fn->createBlock("forc.exit");
    ctx_.emit<IRBrInstr>(condBB);
    ctx_.setCurrentBlock(condBB);
    auto* cond = stmt->condition ? lowerExpr(stmt->condition)
                                 : ctx_.emit<IRBoolConstInstr>(true);
    ctx_.emit<IRCondBrInstr>(cond, bodyBB, exitBB);
    ctx_.setCurrentBlock(bodyBB);
    ctx_.pushLoop(stepBB, exitBB);
    lowerBlock(stmt->body);
    ctx_.popLoop();
    if (!ctx_.currentBlock()->hasTerminator()) ctx_.emit<IRBrInstr>(stepBB);
    ctx_.setCurrentBlock(stepBB);
    if (stmt->step) lowerExpr(stmt->step);
    if (!ctx_.currentBlock()->hasTerminator()) ctx_.emit<IRBrInstr>(condBB);
    ctx_.setCurrentBlock(exitBB);
}

void IRGen::lowerForStmt(ForStmt* stmt) {
    auto* fn      = ctx_.currentFunction();
    auto* iterBB  = fn->createBlock("for.iter");
    auto* bodyBB  = fn->createBlock("for.body");
    auto* exitBB  = fn->createBlock("for.exit");

    // Evaluate iterable once
    auto* iterVal = lowerExpr(stmt->iterable);
    // Iterator variable alloca
    auto* iterAlloca = ctx_.emit<IRAllocaInstr>("__iter");
    ctx_.emit<IRStoreInstr>(iterAlloca, iterVal);

    ctx_.emit<IRBrInstr>(iterBB);
    ctx_.setCurrentBlock(iterBB);

    // Call .next() on iterator
    auto* nextVal = ctx_.emit<IRCallInstr>(
        stmt->isAsync ? "__iter_next_async" : "__iter_next",
        std::vector<IRValue*>{iterAlloca});
    // Check for null (exhausted)
    auto* nullVal = ctx_.emit<IRConstInstr>(IRConstKind::Null);
    auto* cond    = ctx_.emit<IRCmpInstr>(IRCmpOp::NEq, nextVal, nullVal);
    ctx_.emit<IRCondBrInstr>(cond, bodyBB, exitBB);

    ctx_.setCurrentBlock(bodyBB);
    ctx_.defineLocal(stmt->valueVar, nextVal);
    if (!stmt->indexVar.empty()) {
        auto* index = ctx_.emit<IRCallInstr>("__iter_index",
                                              std::vector<IRValue*>{iterAlloca});
        ctx_.defineLocal(stmt->indexVar, index);
    }
    ctx_.pushLoop(iterBB, exitBB);
    lowerBlock(stmt->body);
    ctx_.popLoop();
    if (!ctx_.currentBlock()->hasTerminator())
        ctx_.emit<IRBrInstr>(iterBB);

    ctx_.setCurrentBlock(exitBB);
}

void IRGen::lowerLoopStmt(LoopStmt* stmt) {
    auto* fn      = ctx_.currentFunction();
    auto* bodyBB  = fn->createBlock("loop.body");
    auto* exitBB  = fn->createBlock("loop.exit");

    ctx_.emit<IRBrInstr>(bodyBB);
    ctx_.setCurrentBlock(bodyBB);

    ctx_.pushLoop(bodyBB, exitBB);
    lowerBlock(stmt->body);
    ctx_.popLoop();

    if (!ctx_.currentBlock()->hasTerminator())
        ctx_.emit<IRBrInstr>(bodyBB);

    ctx_.setCurrentBlock(exitBB);
}

void IRGen::lowerReturnStmt(ReturnStmt* stmt) {
    IRValue* retVal = nullptr;
    if (stmt->value)
        retVal = lowerExpr(stmt->value);
    ctx_.emit<IRReturnInstr>(retVal);
}

void IRGen::lowerDeferStmt(DeferStmt* stmt) {
    ctx_.registerDefer(stmt->expr);
}

void IRGen::lowerMatchStmt(MatchStmt* stmt) {
    auto* subject = lowerExpr(stmt->subject);
    auto* fn      = ctx_.currentFunction();
    auto* exitBB  = fn->createBlock("match.exit");

    for (auto* arm : stmt->arms) {
        auto* armBB  = fn->createBlock("match.arm");
        auto* skipBB = fn->createBlock("match.skip");

        // Pattern test
        auto* matches = ctx_.emitPatternTest(subject, arm->pattern);
        ctx_.emit<IRCondBrInstr>(matches, armBB, skipBB);

        ctx_.setCurrentBlock(armBB);
        if (arm->bodyBlock)  lowerBlock(arm->bodyBlock);
        else if (arm->bodyExpr) lowerExpr(arm->bodyExpr);
        if (!ctx_.currentBlock()->hasTerminator())
            ctx_.emit<IRBrInstr>(exitBB);

        ctx_.setCurrentBlock(skipBB);
    }

    // Fall through to exit (for exhaustiveness, sema ensures all cases covered)
    ctx_.emit<IRBrInstr>(exitBB);
    ctx_.setCurrentBlock(exitBB);
}

void IRGen::lowerUseLetStmt(UseLetStmt* stmt) {
    auto* resource = lowerExpr(stmt->resource);
    auto* slot = ctx_.emit<IRAllocaInstr>(stmt->name);
    ctx_.emit<IRStoreInstr>(slot, resource);
    ctx_.defineLocal(stmt->name, slot);
    lowerBlock(stmt->body);
    if (!ctx_.currentBlock()->hasTerminator())
        ctx_.emit<IRCallInstr>("__resource_close", std::vector<IRValue*>{slot});
}

void IRGen::lowerTryCatchStmt(TryCatchStmt* stmt) {
    // Panic handling is represented by the runtime boundary; the runtime
    // selects the catch continuation when a panic is raised.
    auto* fn = ctx_.currentFunction();
    auto* catchBB = fn->createBlock("try.catch");
    auto* exitBB = fn->createBlock("try.exit");
    ctx_.emit<IRCallInstr>("__panic_try_begin", std::vector<IRValue*>{});
    lowerBlock(stmt->tryBlock);
    if (!ctx_.currentBlock()->hasTerminator()) {
        ctx_.emit<IRCallInstr>("__panic_try_end", std::vector<IRValue*>{});
        ctx_.emit<IRBrInstr>(exitBB);
    }
    ctx_.setCurrentBlock(catchBB);
    auto* panic = ctx_.emit<IRCallInstr>("__panic_current", std::vector<IRValue*>{});
    ctx_.defineLocal(stmt->catchVar, panic);
    lowerBlock(stmt->catchBlock);
    if (!ctx_.currentBlock()->hasTerminator()) ctx_.emit<IRBrInstr>(exitBB);
    ctx_.setCurrentBlock(exitBB);
}

void IRGen::lowerSelectStmt(SelectStmt* stmt) {
    // Selection is delegated to the runtime, while each arm remains a normal
    // VEX block so its expressions and cleanup are still lowered.
    auto* fn = ctx_.currentFunction();
    auto* exitBB = fn->createBlock("select.exit");
    for (auto& arm : stmt->arms) {
        auto* armBB = fn->createBlock("select.arm");
        auto* ready = arm.kind == SelectArm::Kind::Recv
            ? lowerExpr(arm.chanExpr)
            : (arm.kind == SelectArm::Kind::Timeout
                ? lowerExpr(arm.timeoutDur)
                : ctx_.emit<IRBoolConstInstr>(true));
        auto* nextBB = fn->createBlock("select.next");
        auto* selected = ctx_.emit<IRCallInstr>("__select_ready", std::vector<IRValue*>{ready});
        ctx_.emit<IRCondBrInstr>(selected, armBB, nextBB);
        ctx_.setCurrentBlock(armBB);
        if (!arm.bindVar.empty() && arm.chanExpr)
            ctx_.defineLocal(arm.bindVar, ctx_.emit<IRCallInstr>("__select_value", std::vector<IRValue*>{ready}));
        lowerBlock(arm.body);
        if (!ctx_.currentBlock()->hasTerminator()) ctx_.emit<IRBrInstr>(exitBB);
        ctx_.setCurrentBlock(nextBB);
    }
    if (!ctx_.currentBlock()->hasTerminator()) ctx_.emit<IRBrInstr>(exitBB);
    ctx_.setCurrentBlock(exitBB);
}

void IRGen::lowerLabeledStmt(LabeledStmt* stmt) {
    // Labels are consumed by the loop stack in a later control-flow pass;
    // lowering the wrapped statement preserves the actual control flow.
    if (stmt->inner) lowerStmt(stmt->inner);
}

// ── Expression lowering ───────────────────────────────────────────────────────

IRValue* IRGen::lowerExpr(ExprNode* expr) {
    if (!expr) return ctx_.emit<IRConstInstr>(IRConstKind::Void);

    switch (expr->kind()) {
        case ASTNodeKind::IntLitExpr: {
            auto* e = static_cast<IntLitExpr*>(expr);
            return ctx_.emit<IRIntConstInstr>(e->value, e->suffix, e->base,
                                              std::string(e->spelling));
        }
        case ASTNodeKind::FloatLitExpr: {
            auto* e = static_cast<FloatLitExpr*>(expr);
            return ctx_.emit<IRFloatConstInstr>(e->value, e->suffix);
        }
        case ASTNodeKind::StringLitExpr: {
            auto* e = static_cast<StringLitExpr*>(expr);
            return ctx_.emit<IRStringConstInstr>(e->value);
        }
        case ASTNodeKind::MultilineStrExpr:
            return ctx_.emit<IRStringConstInstr>(static_cast<MultilineStrExpr*>(expr)->value);
        case ASTNodeKind::FmtStringExpr: {
            auto* e = static_cast<FmtStringExpr*>(expr);
            std::vector<IRValue*> parts;
            for (const auto& seg : e->segments)
                parts.push_back(seg.kind == FmtSegment::Kind::Text
                    ? static_cast<IRValue*>(ctx_.emit<IRStringConstInstr>(seg.text))
                    : lowerExpr(seg.expr));
            return ctx_.emit<IRCallInstr>("__fmt_string", parts);
        }
        case ASTNodeKind::CharLitExpr: {
            auto* e = static_cast<CharLitExpr*>(expr);
            return ctx_.emit<IRIntConstInstr>(e->codepoint,
                                              IntSuffix::u32, 10);
        }
        case ASTNodeKind::BoolLitExpr: {
            auto* e = static_cast<BoolLitExpr*>(expr);
            return ctx_.emit<IRBoolConstInstr>(e->value);
        }
        case ASTNodeKind::NullLitExpr:
            return ctx_.emit<IRConstInstr>(IRConstKind::Null);

        case ASTNodeKind::IdentExpr: {
            auto* e = static_cast<IdentExpr*>(expr);
            return ctx_.lookupOrLoad(e->name);
        }

        case ASTNodeKind::BinaryExpr: {
            auto* e = static_cast<BinaryExpr*>(expr);
            auto* lhs = lowerExpr(e->left);
            auto* rhs = lowerExpr(e->right);
            return ctx_.emit<IRBinOpInstr>(e->op, lhs, rhs);
        }

        case ASTNodeKind::UnaryExpr: {
            auto* e = static_cast<UnaryExpr*>(expr);
            auto* operand = lowerExpr(e->operand);
            return ctx_.emit<IRUnaryOpInstr>(e->op, operand, e->isPostfix);
        }

        case ASTNodeKind::AssignExpr: {
            auto* e = static_cast<AssignExpr*>(expr);
            auto* rhs = lowerExpr(e->value);
            auto* target = ctx_.lowerLValue(e->target);
            ctx_.emit<IRStoreInstr>(target, rhs);
            return rhs;
        }

        case ASTNodeKind::CallExpr: {
            auto* e = static_cast<CallExpr*>(expr);
            std::vector<IRValue*> args;
            for (auto& arg : e->args)
                args.push_back(lowerExpr(arg.value));

            // Resolve @extern by its declaration, including calls through a
            // module member (io.println) and selective/open imports
            // (println).  This is the general rule; the runtime table below
            // remains a compatibility fallback for old ASTs.
            std::string declaredExtern;
            if (e->callee && e->callee->is(ASTNodeKind::IdentExpr)) {
                auto name = std::string(e->callee->as<IdentExpr>()->name);
                auto it = externSymbols_.find(name);
                if (it != externSymbols_.end()) declaredExtern = it->second;
            } else if (e->callee && e->callee->is(ASTNodeKind::MemberExpr)) {
                auto* member = static_cast<MemberExpr*>(e->callee);
                std::string aliasQualified;
                if (member->base && member->base->is(ASTNodeKind::IdentExpr)) {
                    aliasQualified =
                        std::string(member->base->as<IdentExpr>()->name) +
                        "__" + std::string(member->member);
                }
                auto it = externSymbols_.find(aliasQualified);
                if (it == externSymbols_.end())
                    it = externSymbols_.find(std::string(member->member));
                if (it != externSymbols_.end()) declaredExtern = it->second;
            }
            if (!declaredExtern.empty())
                return ctx_.emit<IRCallInstr>(declaredExtern, args);

            if (e->callee && e->callee->is(ASTNodeKind::MemberExpr)) {
                auto* member = static_cast<MemberExpr*>(e->callee);
                if (member->base && member->base->is(ASTNodeKind::IdentExpr)) {
                    const std::string qualifiedName =
                        std::string(member->base->as<IdentExpr>()->name) +
                        "__" + std::string(member->member);

                    // A module alias is a source-level lookup qualifier.  It
                    // is not part of the emitted symbol for an ordinary VEX
                    // function: lowerFnDecl() emits that function using its
                    // declared name.  @extern is handled above and replaces
                    // the name with the declaration's explicit ABI name.
                    // Keep the qualified spelling only for legacy runtime
                    // compatibility mappings.
                    std::string name = std::string(member->member);
                    static const struct { const char* vex; const char* rt; } rtMap[] = {
                        {"io__println", "vex_println"},
                        {"io__print", "vex_print"},
                        {"io__eprintln", "vex_eprintln"},
                        {"io__eprint", "vex_eprint"},
                        {"io__flush", "vex_flush_stdout"},
                        {nullptr, nullptr}
                    };
                    for (auto* p = rtMap; p->vex; ++p)
                        if (qualifiedName == p->vex) { name = p->rt; break; }
                    return ctx_.emit<IRCallInstr>(name, args);
                }
            }
            // If callee is a ModulePathExpr, use the mangled name directly
            if (e->callee && e->callee->is(ASTNodeKind::ModulePathExpr)) {
                auto* pe = static_cast<ModulePathExpr*>(e->callee);
                std::string name;
                for (size_t si = 0; si < pe->segments.size(); ++si) {
                    if (si) name += "__";
                    name += std::string(pe->segments[si]);
                }
                // Map to runtime name
                static const struct { const char* vex; const char* rt; } rtMap[] = {
                    {"io__println",   "vex_println"},
                    {"io__print",     "vex_print"},
                    {"io__eprintln",  "vex_eprintln"},
                    {"io__eprint",    "vex_eprint"},
                    {"io__readLine",  "vex_readline"},
                    {"io__flush",     "vex_flush_stdout"},
                    {"os__exit",      "vex_process_exit"},
                    {"math__sqrt",    "vex_math_sqrt"},
                    {"math__abs",     "vex_math_abs_f64"},
                    {"math__floor",   "vex_math_floor"},
                    {"math__ceil",    "vex_math_ceil"},
                    {"math__round",   "vex_math_round"},
                    {"math__pow",     "vex_math_pow"},
                    {"math__sin",     "vex_math_sin"},
                    {"math__cos",     "vex_math_cos"},
                    {"math__tan",     "vex_math_tan"},
                    {"math__log",     "vex_math_log"},
                    {"math__log2",    "vex_math_log2"},
                    {"math__random",  "vex_random_f64"},
                    {"time__now",     "vex_time_now_ms"},
                    {"time__sleep",   "vex_time_sleep_ms"},
                    {nullptr, nullptr}
                };
                for (auto* p = rtMap; p->vex; ++p)
                    if (name == p->vex) { name = p->rt; break; }
                return ctx_.emit<IRCallInstr>(name, args);
            }
            auto* callee = lowerExpr(e->callee);
            return ctx_.emit<IRCallInstr>(callee, args);
        }

        case ASTNodeKind::MemberExpr: {
            auto* e = static_cast<MemberExpr*>(expr);
            auto* base = lowerExpr(e->base);
            return ctx_.emit<IRGepInstr>(base, e->member);
        }

        case ASTNodeKind::IndexExpr: {
            auto* e = static_cast<IndexExpr*>(expr);
            auto* base = lowerExpr(e->base);
            auto* idx  = lowerExpr(e->index);
            return ctx_.emit<IRIndexInstr>(base, idx);
        }

        case ASTNodeKind::IfExpr: {
            auto* e = static_cast<IfExpr*>(expr);
            auto* cond = lowerExpr(e->condition);
            auto* fn   = ctx_.currentFunction();
            auto* thenBB  = fn->createBlock("ifexpr.then");
            auto* elseBB  = fn->createBlock("ifexpr.else");
            auto* mergeBB = fn->createBlock("ifexpr.merge");
            ctx_.emit<IRCondBrInstr>(cond, thenBB, elseBB);

            ctx_.setCurrentBlock(thenBB);
            auto* thenVal = lowerExpr(e->thenBranch);
            ctx_.emit<IRBrInstr>(mergeBB);
            auto* thenEnd = ctx_.currentBlock();

            ctx_.setCurrentBlock(elseBB);
            IRValue* elseVal = nullptr;
            if (e->elseBranch) elseVal = lowerExpr(e->elseBranch);
            ctx_.emit<IRBrInstr>(mergeBB);
            auto* elseEnd = ctx_.currentBlock();

            ctx_.setCurrentBlock(mergeBB);
            return ctx_.emit<IRPhiInstr>(
                std::vector<std::pair<IRValue*, IRBlock*>>{{thenVal, thenEnd},
                                                           {elseVal, elseEnd}});
        }

        case ASTNodeKind::ErrorPropExpr: {
            auto* e = static_cast<ErrorPropExpr*>(expr);
            auto* inner = lowerExpr(e->inner);
            return ctx_.emitErrorProp(inner);
        }

        case ASTNodeKind::CastExpr: {
            auto* e = static_cast<CastExpr*>(expr);
            auto* val = lowerExpr(e->expr);
            return ctx_.emit<IRCastInstr>(val, e->targetType);
        }
        case ASTNodeKind::SafeCastExpr: {
            auto* e = static_cast<SafeCastExpr*>(expr);
            return ctx_.emit<IRCallInstr>("__safe_cast",
                std::vector<IRValue*>{lowerExpr(e->expr)});
        }
        case ASTNodeKind::TypeCheckExpr: {
            auto* e = static_cast<TypeCheckExpr*>(expr);
            return ctx_.emit<IRCallInstr>("__type_check",
                std::vector<IRValue*>{lowerExpr(e->expr)});
        }
        case ASTNodeKind::SafeCallExpr: {
            auto* e = static_cast<SafeCallExpr*>(expr);
            std::vector<IRValue*> args{lowerExpr(e->base)};
            for (const auto& arg : e->args) args.push_back(lowerExpr(arg.value));
            return ctx_.emit<IRCallInstr>("__safe_call_" + std::string(e->member), args);
        }
        case ASTNodeKind::PipeExpr: {
            auto* e = static_cast<PipeExpr*>(expr);
            return ctx_.emit<IRCallInstr>("__pipe",
                std::vector<IRValue*>{lowerExpr(e->left), lowerExpr(e->right)});
        }

        case ASTNodeKind::BlockExpr: {
            auto* e = static_cast<BlockExpr*>(expr);
            lowerBlock(e->block);
            return e->block->trailingExpr
                ? ctx_.lastValue()
                : ctx_.emit<IRConstInstr>(IRConstKind::Void);
        }

        case ASTNodeKind::RangeExpr: {
            auto* e   = static_cast<RangeExpr*>(expr);
            auto* lo  = lowerExpr(e->start);
            auto* hi  = lowerExpr(e->end);
            return ctx_.emit<IRRangeInstr>(lo, hi, e->inclusive);
        }

        case ASTNodeKind::NullCoalesceExpr: {
            auto* e   = static_cast<NullCoalesceExpr*>(expr);
            auto* lhs = lowerExpr(e->left);
            auto* rhs = lowerExpr(e->right);
            return ctx_.emit<IRNullCoalesceInstr>(lhs, rhs);
        }

        case ASTNodeKind::TupleExpr: {
            auto* e = static_cast<TupleExpr*>(expr);
            std::vector<IRValue*> elems;
            for (auto* el : e->elements)
                elems.push_back(lowerExpr(el));
            return ctx_.emit<IRTupleInstr>(elems);
        }

        case ASTNodeKind::ListExpr: {
            auto* e = static_cast<ListExpr*>(expr);
            std::vector<IRValue*> elems;
            for (auto* el : e->elements)
                elems.push_back(lowerExpr(el));
            return ctx_.emit<IRListInstr>(elems);
        }
        case ASTNodeKind::MapExpr: {
            auto* e = static_cast<MapExpr*>(expr);
            std::vector<IRValue*> elems;
            for (const auto& entry : e->entries) {
                elems.push_back(lowerExpr(entry.key));
                elems.push_back(lowerExpr(entry.value));
            }
            return ctx_.emit<IRCallInstr>("__map_new", elems);
        }
        case ASTNodeKind::SetExpr: {
            auto* e = static_cast<SetExpr*>(expr);
            std::vector<IRValue*> elems;
            for (auto* item : e->elements) elems.push_back(lowerExpr(item));
            return ctx_.emit<IRCallInstr>("__set_new", elems);
        }
        case ASTNodeKind::StructLitExpr: {
            auto* e = static_cast<StructLitExpr*>(expr);
            std::vector<IRValue*> args;
            for (const auto& field : e->fields) args.push_back(lowerExpr(field.value));
            if (e->spreadFrom) args.push_back(lowerExpr(e->spreadFrom));
            return ctx_.emit<IRCallInstr>("__struct_new", args);
        }
        case ASTNodeKind::MatchExpr: {
            auto* e = static_cast<MatchExpr*>(expr);
            auto* subject = lowerExpr(e->subject);
            auto* fn = ctx_.currentFunction();
            auto* exitBB = fn->createBlock("matchexpr.exit");
            std::vector<std::pair<IRValue*, IRBlock*>> incoming;
            for (auto* arm : e->arms) {
                auto* armBB = fn->createBlock("matchexpr.arm");
                auto* nextBB = fn->createBlock("matchexpr.next");
                auto* test = ctx_.emitPatternTest(subject, arm->pattern);
                ctx_.emit<IRCondBrInstr>(test, armBB, nextBB);
                ctx_.setCurrentBlock(armBB);
                auto* value = arm->bodyExpr ? lowerExpr(arm->bodyExpr)
                    : ctx_.emit<IRConstInstr>(IRConstKind::Void);
                auto* end = ctx_.currentBlock();
                if (!end->hasTerminator()) ctx_.emit<IRBrInstr>(exitBB);
                incoming.emplace_back(value, end);
                ctx_.setCurrentBlock(nextBB);
            }
            if (!ctx_.currentBlock()->hasTerminator()) ctx_.emit<IRBrInstr>(exitBB);
            ctx_.setCurrentBlock(exitBB);
            return ctx_.emit<IRPhiInstr>(std::move(incoming));
        }

        case ASTNodeKind::LambdaExpr: {
            auto* e = static_cast<LambdaExpr*>(expr);
            return ctx_.emitLambda(e);
        }

        case ASTNodeKind::ModulePathExpr: {
            // A module path expression (e.g. io::println) used as a value
            // is an indirect reference to a function or value in another module.
            // We lower it to a string key that the CallExpr handler uses.
            auto* e = static_cast<ModulePathExpr*>(expr);
            // Build mangled name: segments joined by _
            std::string name;
            for (size_t si = 0; si < e->segments.size(); ++si) {
                if (si) name += "__";
                name += std::string(e->segments[si]);
            }
            // Map well-known stdlib paths to runtime ABI names
            static const struct { const char* vex; const char* rt; } rtMap[] = {
                {"io__println",   "vex_println"},
                {"io__print",     "vex_print"},
                {"io__eprintln",  "vex_eprintln"},
                {"io__eprint",    "vex_eprint"},
                {"io__readLine",  "vex_readline"},
                {"io__flush",     "vex_flush_stdout"},
                {"os__exit",      "vex_process_exit"},
                {"os__args",      "vex_env_args"},
                {"os__env",       "vex_env_get"},
                {"math__sqrt",    "vex_math_sqrt"},
                {"math__abs",     "vex_math_abs_f64"},
                {"math__floor",   "vex_math_floor"},
                {"math__ceil",    "vex_math_ceil"},
                {"math__round",   "vex_math_round"},
                {"math__pow",     "vex_math_pow"},
                {"math__sin",     "vex_math_sin"},
                {"math__cos",     "vex_math_cos"},
                {"math__tan",     "vex_math_tan"},
                {"math__log",     "vex_math_log"},
                {"math__log2",    "vex_math_log2"},
                {"math__random",  "vex_random_f64"},
                {"time__now",     "vex_time_now_ms"},
                {"time__sleep",   "vex_time_sleep_ms"},
                {nullptr, nullptr}
            };
            for (auto* p = rtMap; p->vex; ++p)
                if (name == p->vex) { name = p->rt; break; }
            // Return as a string constant that CallExpr can read as the callee name
            return ctx_.emit<IRStringConstInstr>(name);
        }

        case ASTNodeKind::ComptimeExpr:
            return lowerExpr(static_cast<ComptimeExpr*>(expr)->inner);
        case ASTNodeKind::UnsafeExpr:
            return lowerExpr(static_cast<UnsafeExpr*>(expr)->inner);
        case ASTNodeKind::GenericInstExpr: {
            auto* e = static_cast<GenericInstExpr*>(expr);
            std::vector<IRValue*> args;
            for (const auto& arg : e->args) args.push_back(lowerExpr(arg.value));
            if (e->base && e->base->is(ASTNodeKind::IdentExpr))
                return ctx_.emit<IRCallInstr>(static_cast<IdentExpr*>(e->base)->name, args);
            return ctx_.emit<IRCallInstr>(lowerExpr(e->base), args);
        }
        case ASTNodeKind::AwaitExpr:
            return ctx_.emit<IRCallInstr>("__await",
                std::vector<IRValue*>{lowerExpr(static_cast<AwaitExpr*>(expr)->inner)});
        case ASTNodeKind::YieldExpr: {
            auto* e = static_cast<YieldExpr*>(expr);
            auto* value = e->value ? lowerExpr(e->value)
                                   : ctx_.emit<IRConstInstr>(IRConstKind::Void);
            return ctx_.emit<IRCallInstr>(e->isFrom ? "__yield_from" : "__yield",
                                          std::vector<IRValue*>{value});
        }

        case ASTNodeKind::SelfExpr:
            return ctx_.lookupOrLoad("self");

        case ASTNodeKind::SuperExpr:
            return ctx_.lookupOrLoad("super");

        default:
            // Complex expressions handled by specialized lowering passes
            return ctx_.emit<IRConstInstr>(IRConstKind::Void);
    }
}

} // namespace vex
