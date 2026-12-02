// src/Sema/Sema.cpp



#include "vex/Sema/Sema.h"
#include "vex/Sema/NameResolver.h"
#include "vex/Sema/TypeChecker.h"
#include "vex/Sema/BorrowChecker.h"
#include "vex/Sema/VisibilityChecker.h"
#include "vex/Sema/ExhaustivenessChecker.h"
#include "vex/Sema/ComptimeEvaluator.h"
#include "vex/Sema/DeriveExpander.h"
#include "vex/Sema/DecoratorProcessor.h"
#include "vex/Sema/MoveChecker.h"
#include "vex/Sema/OrphanChecker.h"
#include "vex/Sema/OverflowChecker.h"
#include "vex/Sema/FormatStringChecker.h"
#include "vex/Sema/ImplResolver.h"
#include <functional>

namespace vex {

namespace {

// Enforce the context-sensitive parts of the async/generator rules while the
// AST still has the function flags that describe the enclosing declaration.
// This deliberately lives before IR generation: lowering an invalid `await`
// or `yield` into a runtime call would turn a language error into undefined
// runtime behaviour.
bool validateAsyncAndGeneratorContexts(SemaContext& ctx, ModuleDecl* mod) {
    using ExprWalk = std::function<void(ExprNode*, bool, bool)>;
    using BlockWalk = std::function<void(BlockStmt*, bool, bool)>;
    using StmtWalk = std::function<void(StmtNode*, bool, bool)>;

    ExprWalk walkExpr;
    BlockWalk walkBlock;
    StmtWalk walkStmt;

    walkExpr = [&](ExprNode* e, bool inAsync, bool inGenerator) {
        if (!e) return;
        switch (e->kind()) {
        case ASTNodeKind::AwaitExpr: {
            auto* a = e->as<AwaitExpr>();
            if (!inAsync)
                ctx.diags().emitSimple(DiagID::FLOW_AwaitOutsideAsync,
                    e->location(), "'await' is only valid inside an async function");
            walkExpr(a->inner, inAsync, inGenerator);
            return;
        }
        case ASTNodeKind::YieldExpr: {
            auto* y = e->as<YieldExpr>();
            if (!inGenerator)
                ctx.diags().emitSimple(DiagID::FLOW_YieldOutsideGenerator,
                    e->location(), "'yield' is only valid inside a generator function (fn*)");
            walkExpr(y->value, inAsync, inGenerator);
            return;
        }
        case ASTNodeKind::UnaryExpr: walkExpr(e->as<UnaryExpr>()->operand, inAsync, inGenerator); return;
        case ASTNodeKind::BinaryExpr:
            walkExpr(e->as<BinaryExpr>()->left, inAsync, inGenerator);
            walkExpr(e->as<BinaryExpr>()->right, inAsync, inGenerator); return;
        case ASTNodeKind::AssignExpr:
            walkExpr(e->as<AssignExpr>()->target, inAsync, inGenerator);
            walkExpr(e->as<AssignExpr>()->value, inAsync, inGenerator); return;
        case ASTNodeKind::CallExpr: {
            auto* c = e->as<CallExpr>();
            walkExpr(c->callee, inAsync, inGenerator);
            for (auto& a : c->args) walkExpr(a.value, inAsync, inGenerator);
            return;
        }
        case ASTNodeKind::GenericInstExpr: {
            auto* g = e->as<GenericInstExpr>();
            walkExpr(g->base, inAsync, inGenerator);
            for (auto& a : g->args) walkExpr(a.value, inAsync, inGenerator);
            return;
        }
        case ASTNodeKind::MemberExpr: walkExpr(e->as<MemberExpr>()->base, inAsync, inGenerator); return;
        case ASTNodeKind::IndexExpr:
            walkExpr(e->as<IndexExpr>()->base, inAsync, inGenerator);
            walkExpr(e->as<IndexExpr>()->index, inAsync, inGenerator); return;
        case ASTNodeKind::SafeCallExpr: {
            auto* c = e->as<SafeCallExpr>();
            walkExpr(c->base, inAsync, inGenerator);
            for (auto& a : c->args) walkExpr(a.value, inAsync, inGenerator);
            return;
        }
        case ASTNodeKind::NullCoalesceExpr:
            walkExpr(e->as<NullCoalesceExpr>()->left, inAsync, inGenerator);
            walkExpr(e->as<NullCoalesceExpr>()->right, inAsync, inGenerator); return;
        case ASTNodeKind::ErrorPropExpr: walkExpr(e->as<ErrorPropExpr>()->inner, inAsync, inGenerator); return;
        case ASTNodeKind::PipeExpr:
            walkExpr(e->as<PipeExpr>()->left, inAsync, inGenerator);
            walkExpr(e->as<PipeExpr>()->right, inAsync, inGenerator); return;
        case ASTNodeKind::RangeExpr:
            walkExpr(e->as<RangeExpr>()->start, inAsync, inGenerator);
            walkExpr(e->as<RangeExpr>()->end, inAsync, inGenerator); return;
        case ASTNodeKind::CastExpr: walkExpr(e->as<CastExpr>()->expr, inAsync, inGenerator); return;
        case ASTNodeKind::SafeCastExpr: walkExpr(e->as<SafeCastExpr>()->expr, inAsync, inGenerator); return;
        case ASTNodeKind::TypeCheckExpr: walkExpr(e->as<TypeCheckExpr>()->expr, inAsync, inGenerator); return;
        case ASTNodeKind::ComptimeExpr: walkExpr(e->as<ComptimeExpr>()->inner, inAsync, inGenerator); return;
        case ASTNodeKind::UnsafeExpr: walkExpr(e->as<UnsafeExpr>()->inner, inAsync, inGenerator); return;
        case ASTNodeKind::TupleExpr:
            for (auto* x : e->as<TupleExpr>()->elements) walkExpr(x, inAsync, inGenerator); return;
        case ASTNodeKind::ListExpr:
            for (auto* x : e->as<ListExpr>()->elements) walkExpr(x, inAsync, inGenerator); return;
        case ASTNodeKind::MapExpr:
            for (auto& x : e->as<MapExpr>()->entries) { walkExpr(x.key, inAsync, inGenerator); walkExpr(x.value, inAsync, inGenerator); }
            return;
        case ASTNodeKind::StructLitExpr: {
            auto* s = e->as<StructLitExpr>();
            walkExpr(s->typeName, inAsync, inGenerator);
            walkExpr(s->spreadFrom, inAsync, inGenerator);
            for (auto& f : s->fields) walkExpr(f.value, inAsync, inGenerator);
            return;
        }
        case ASTNodeKind::IfExpr: {
            auto* x = e->as<IfExpr>();
            walkExpr(x->condition, inAsync, inGenerator);
            walkExpr(x->thenBranch, inAsync, inGenerator);
            walkExpr(x->elseBranch, inAsync, inGenerator); return;
        }
        case ASTNodeKind::BlockExpr: walkBlock(e->as<BlockExpr>()->block, inAsync, inGenerator); return;
        default: return;
        }
    };

    walkBlock = [&](BlockStmt* b, bool inAsync, bool inGenerator) {
        if (!b) return;
        for (auto* s : b->stmts) walkStmt(s, inAsync, inGenerator);
        walkExpr(b->trailingExpr, inAsync, inGenerator);
    };

    walkStmt = [&](StmtNode* s, bool inAsync, bool inGenerator) {
        if (!s) return;
        switch (s->kind()) {
        case ASTNodeKind::ExprStmt: walkExpr(s->as<ExprStmt>()->expr, inAsync, inGenerator); return;
        case ASTNodeKind::VarDeclStmt:
            for (auto& b : s->as<VarDeclStmt>()->bindings) walkExpr(b.initializer, inAsync, inGenerator); return;
        case ASTNodeKind::ReturnStmt: {
            auto* r = s->as<ReturnStmt>();
            if (inGenerator && r->value)
                ctx.diags().emitSimple(DiagID::FLOW_ReturnInGenerator, r->location(),
                                        "a generator cannot return a value");
            walkExpr(r->value, inAsync, inGenerator); return;
        }
        case ASTNodeKind::IfStmt: {
            auto* x = s->as<IfStmt>();
            for (auto& b : x->branches) { walkExpr(b.condition, inAsync, inGenerator); walkExpr(b.ifLetExpr, inAsync, inGenerator); walkBlock(b.body, inAsync, inGenerator); }
            walkBlock(x->elseBranch, inAsync, inGenerator); return;
        }
        case ASTNodeKind::WhileStmt: { auto* x=s->as<WhileStmt>(); walkExpr(x->condition,inAsync,inGenerator); walkExpr(x->whileLetExpr,inAsync,inGenerator); walkBlock(x->body,inAsync,inGenerator); return; }
        case ASTNodeKind::DoWhileStmt: { auto* x=s->as<DoWhileStmt>(); walkBlock(x->body,inAsync,inGenerator); walkExpr(x->condition,inAsync,inGenerator); return; }
        case ASTNodeKind::ForStmt: { auto* x=s->as<ForStmt>(); walkExpr(x->iterable,inAsync,inGenerator); walkExpr(x->stepExpr,inAsync,inGenerator); walkBlock(x->body,inAsync,inGenerator); return; }
        case ASTNodeKind::ForCStmt: { auto* x=s->as<ForCStmt>(); walkStmt(x->init,inAsync,inGenerator); walkExpr(x->condition,inAsync,inGenerator); walkExpr(x->step,inAsync,inGenerator); walkBlock(x->body,inAsync,inGenerator); return; }
        case ASTNodeKind::LoopStmt: walkBlock(s->as<LoopStmt>()->body,inAsync,inGenerator); return;
        case ASTNodeKind::MatchStmt: { auto* x=s->as<MatchStmt>(); walkExpr(x->subject,inAsync,inGenerator); for(auto* a:x->arms){walkExpr(a->guard,inAsync,inGenerator);walkExpr(a->bodyExpr,inAsync,inGenerator);walkBlock(a->bodyBlock,inAsync,inGenerator);} return; }
        case ASTNodeKind::DeferStmt: walkExpr(s->as<DeferStmt>()->expr,inAsync,inGenerator); return;
        case ASTNodeKind::UseLetStmt: walkExpr(s->as<UseLetStmt>()->resource,inAsync,inGenerator); walkBlock(s->as<UseLetStmt>()->body,inAsync,inGenerator); return;
        case ASTNodeKind::TryCatchStmt: walkBlock(s->as<TryCatchStmt>()->tryBlock,inAsync,inGenerator); walkBlock(s->as<TryCatchStmt>()->catchBlock,inAsync,inGenerator); return;
        case ASTNodeKind::SelectStmt: for(auto& a:s->as<SelectStmt>()->arms){walkExpr(a.chanExpr,inAsync,inGenerator);walkExpr(a.timeoutDur,inAsync,inGenerator);walkBlock(a.body,inAsync,inGenerator);} return;
        case ASTNodeKind::UnsafeStmt: walkBlock(s->as<UnsafeStmt>()->body,inAsync,inGenerator); return;
        case ASTNodeKind::LabeledStmt: walkStmt(s->as<LabeledStmt>()->inner,inAsync,inGenerator); return;
        default: return;
        }
    };

    std::function<void(DeclNode*)> walkDecl = [&](DeclNode* d) {
        if (!d) return;
        if (d->isa<FnDecl>()) {
            auto* f = d->as<FnDecl>();
            walkBlock(f->body, f->isAsync, f->isGenerator);
        } else if (d->isa<StructDecl>()) {
            for (auto* m : d->as<StructDecl>()->members) walkDecl(m);
        } else if (d->isa<ClassDecl>()) {
            for (auto* m : d->as<ClassDecl>()->members) walkDecl(m);
        } else if (d->isa<EnumDecl>()) {
            for (auto* m : d->as<EnumDecl>()->methods) walkDecl(m);
        } else if (d->isa<TraitDecl>()) {
            for (auto* m : d->as<TraitDecl>()->members) walkDecl(m);
        } else if (d->isa<InterfaceDecl>()) {
            for (auto* m : d->as<InterfaceDecl>()->methods) walkDecl(m);
        } else if (d->isa<ImplDecl>()) {
            for (auto* m : d->as<ImplDecl>()->members) walkDecl(m);
        }
    };
    for (auto* d : mod->decls) walkDecl(d);
    return !ctx.hasErrors();
}

} // namespace

bool Sema::run(ModuleDecl* mod) {
    if (!mod) return false;

    // Phase 1: expand derives and decorators first
    {
        DeriveExpander derive(ctx_);
        if (!derive.run(mod)) return false;
    }
    {
        DecoratorProcessor deco(ctx_);
        if (!deco.run(mod)) return false;
    }

    // Phase 2: name resolution
    if (!resolveNames(mod)) return false;

    // Phase 3: type checking + inference
    if (!checkTypes(mod)) return false;

    if (!validateAsyncAndGeneratorContexts(ctx_, mod)) return false;

    // Phase 4: exhaustiveness
    if (!checkExhaustiveness(mod)) return false;

    // Phase 5: borrow / ownership / move checking
    if (!checkBorrows(mod)) return false;

    // Phase 6: visibility
    if (!checkVisibility(mod)) return false;

    // Phase 7: comptime evaluation
    if (!evaluateComptime(mod)) return false;

    // Phase 8: overflow detection
    {
        OverflowChecker oc(ctx_);
        if (!oc.run(mod)) return false;
    }

    // Phase 9: format string validation
    {
        FormatStringChecker fsc(ctx_);
        if (!fsc.run(mod)) return false;
    }

    // Phase 10: orphan rule
    {
        OrphanChecker oc(ctx_);
        if (!oc.run(mod)) return false;
    }

    return !ctx_.hasErrors();
}

bool Sema::resolveNames(ModuleDecl* mod) {
    NameResolver nr(ctx_);
    return nr.run(mod);
}

bool Sema::checkTypes(ModuleDecl* mod) {
    TypeChecker tc(ctx_);
    return tc.run(mod);
}

bool Sema::checkBorrows(ModuleDecl* mod) {
    BorrowChecker bc(ctx_);
    MoveChecker   mc(ctx_);
    return bc.run(mod) && mc.run(mod);
}

bool Sema::checkVisibility(ModuleDecl* mod) {
    VisibilityChecker vc(ctx_);
    return vc.run(mod);
}

bool Sema::checkExhaustiveness(ModuleDecl* mod) {
    ExhaustivenessChecker ec(ctx_);
    return ec.run(mod);
}

bool Sema::evaluateComptime(ModuleDecl* mod) {
    ComptimeEvaluator ce(ctx_);
    return ce.run(mod);
}

} // namespace vex

