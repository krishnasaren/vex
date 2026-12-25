// src/Sema/Check/MoveCheck.cpp — use-after-move detection.
//
// Reading a move-only variable by value moves it out; any later use is an error until it is
// assigned again.  The ownership contexts here mirror the code generator exactly: a place is
// *moved* where the generator asks for an owned value, and merely *read* everywhere else.
#include "vex/Sema/Checker.h"

#include <unordered_map>
#include <unordered_set>

namespace vex::sema {

namespace {

struct MoveState {
    std::unordered_map<const Entity*, SourceLocation> moved;   // entity -> where it was moved
    bool dead = false;                                          // control cannot reach here
};

class MoveChecker {
public:
    MoveChecker(DiagnosticEngine& d, Program& p) : diags_(d), P(p) {}

    bool run() {
        for (Entity* fe : P.functions) {
            if (fe->isExtern || !fe->decl) continue;
            BlockStmt* body = nullptr;
            if (fe->decl->is(ASTNodeKind::InitDecl)) body = fe->decl->as<InitDecl>()->body;
            else if (fe->decl->is(ASTNodeKind::DeinitDecl)) body = fe->decl->as<DeinitDecl>()->body;
            else if (fe->fn) body = fe->fn->body;
            if (!body) continue;
            MoveState st;
            state_ = &st;
            reported_.clear();
            block(body);
        }
        return !failed_;
    }

private:
    DiagnosticEngine& diags_;
    Program& P;
    MoveState* state_ = nullptr;
    bool failed_ = false;
    bool reporting_ = true;
    std::unordered_set<const Entity*> reported_;

    void error(DiagID id, SourceLocation loc, const std::string& msg) {
        if (!reporting_) return;
        failed_ = true;
        diags_.report(id, loc, msg);
    }

    static MoveState merge(const MoveState& a, const MoveState& b) {
        if (a.dead) return b;
        if (b.dead) return a;
        MoveState r = a;
        for (auto& [e, loc] : b.moved) r.moved.emplace(e, loc);
        return r;
    }

    // ── places ────────────────────────────────────────────────────────────────

    static Entity* rootLocal(ExprNode* e) {
        if (e->is(ASTNodeKind::IdentExpr) && (Res)e->sem.kind == Res::Local) return e->sem.entity;
        if (e->is(ASTNodeKind::SelfExpr)) return e->sem.entity;
        return nullptr;
    }

    void useLocal(Entity* en, SourceLocation loc) {
        auto it = state_->moved.find(en);
        if (it == state_->moved.end() || state_->dead) return;
        if (!reported_.insert(en).second && reporting_) return;
        error(DiagID::BORROW_UseAfterMove, loc, "use of moved value '" + std::string(en->name) + "'");
        diags_.report(DiagID::BORROW_UseAfterMove, it->second, "value moved here; borrow it with '&' or clone it instead");
    }

    // The root variable of a place expression (a.b[i].c -> a).
    Entity* placeRoot(ExprNode* e) {
        switch (e->kind()) {
        case ASTNodeKind::IdentExpr: case ASTNodeKind::SelfExpr: return rootLocal(e);
        case ASTNodeKind::MemberExpr: return placeRoot(e->as<MemberExpr>()->base);
        case ASTNodeKind::IndexExpr: return placeRoot(e->as<IndexExpr>()->base);
        case ASTNodeKind::CoerceExpr: return placeRoot(e->as<CoerceExpr>()->inner);
        default: return nullptr;
        }
    }

    // ── expressions ───────────────────────────────────────────────────────────

    void expr(ExprNode* e, bool owned) {
        if (!e || state_->dead) { if (e && !state_->dead) {} return; }
        const Type* t = e->sem.type;
        switch (e->kind()) {
        case ASTNodeKind::IdentExpr: case ASTNodeKind::SelfExpr: {
            Entity* en = rootLocal(e);
            if (!en) return;
            useLocal(en, e->location());
            if (owned && t && isMoveOnly(t) && !en->isBorrowedBinding) state_->moved[en] = e->location();
            return;
        }
        case ASTNodeKind::MemberExpr: case ASTNodeKind::IndexExpr: {
            ExprNode* base = e->is(ASTNodeKind::MemberExpr) ? e->as<MemberExpr>()->base : e->as<IndexExpr>()->base;
            if (e->is(ASTNodeKind::IndexExpr)) expr(e->as<IndexExpr>()->index, false);
            expr(base, false);
            if (owned && t && isMoveOnly(t) && (e->sem.kind == (uint8_t)Res::Field || e->sem.kind == (uint8_t)Res::TupleField ||
                                                e->is(ASTNodeKind::IndexExpr)))
                error(DiagID::BORROW_MovedWhileBorrowed, e->location(),
                      "cannot move a non-Copy value out of a field or element; borrow it with '&' or clone it");
            return;
        }
        case ASTNodeKind::UnaryExpr: {
            auto* u = e->as<UnaryExpr>();
            if (u->op == TokenKind::KW_move || u->op == TokenKind::KW_copy) { expr(u->operand, true); return; }
            if (u->op == TokenKind::Star && owned && t && isMoveOnly(t))
                error(DiagID::BORROW_MovedWhileBorrowed, e->location(), "cannot move a non-Copy value out of a reference");
            expr(u->operand, false);
            return;
        }
        case ASTNodeKind::CoerceExpr: expr(e->as<CoerceExpr>()->inner, owned); return;
        case ASTNodeKind::BinaryExpr: {
            auto* b = e->as<BinaryExpr>();
            expr(b->left, false);
            if (b->op == TokenKind::AmpAmp || b->op == TokenKind::PipePipe) {
                MoveState before = *state_;
                expr(b->right, false);
                *state_ = merge(before, *state_);
            } else {
                expr(b->right, false);
            }
            return;
        }
        case ASTNodeKind::AssignExpr: {
            auto* a = e->as<AssignExpr>();
            if (a->target->is(ASTNodeKind::TupleExpr)) {
                for (auto* v : a->value->as<TupleExpr>()->elements) expr(v, true);
                for (auto* tg : a->target->as<TupleExpr>()->elements) assignTo(tg, e);
                return;
            }
            expr(a->value, a->op == TokenKind::Assign);
            if (a->op == TokenKind::Assign) assignTo(a->target, e);
            else expr(a->target, false);
            return;
        }
        case ASTNodeKind::CallExpr: callExpr(e->as<CallExpr>(), e); return;
        case ASTNodeKind::TupleExpr: for (auto* x : e->as<TupleExpr>()->elements) expr(x, true); return;
        case ASTNodeKind::ListExpr: for (auto* x : e->as<ListExpr>()->elements) expr(x, true); return;
        case ASTNodeKind::StructLitExpr: {
            auto* s = e->as<StructLitExpr>();
            if (s->spreadFrom) expr(s->spreadFrom, false);
            for (auto& f : s->fields) expr(f.value, true);
            return;
        }
        case ASTNodeKind::FmtStringExpr:
            for (auto& seg : e->as<FmtStringExpr>()->segments) if (seg.expr) expr(seg.expr, false);
            return;
        case ASTNodeKind::CastExpr: expr(e->as<CastExpr>()->expr, false); return;
        case ASTNodeKind::ComptimeExpr: expr(e->as<ComptimeExpr>()->inner, owned); return;
        case ASTNodeKind::UnsafeExpr: expr(e->as<UnsafeExpr>()->inner, owned); return;
        case ASTNodeKind::BlockExpr: block(e->as<BlockExpr>()->block, true); return;
        case ASTNodeKind::IfExpr: {
            auto* i = e->as<IfExpr>();
            expr(i->condition, false);
            MoveState start = *state_;
            expr(i->thenBranch, true);
            MoveState afterThen = *state_;
            *state_ = start;
            if (i->elseBranch) expr(i->elseBranch, true);
            *state_ = merge(afterThen, *state_);
            return;
        }
        case ASTNodeKind::MatchExpr: {
            auto* m = e->as<MatchExpr>();
            matchArms(m->subject, m->arms, true);
            return;
        }
        case ASTNodeKind::LambdaExpr: {
            auto* l = e->as<LambdaExpr>();
            auto it = P.lambdas.find(l);
            if (it == P.lambdas.end()) return;
            for (Entity* c : it->second.captures) {
                useLocal(c, e->location());
                if (it->second.mode == 2 && needsDrop(c->type)) state_->moved[c] = e->location();
                if (it->second.mode == 1 && isMoveOnly(c->type))
                    error(DiagID::BORROW_MovedWhileBorrowed, e->location(),
                          "'copy' closure cannot capture the move-only variable '" + std::string(c->name) + "'; use 'move'");
            }
            // the body is its own function: analyse it with fresh state
            MoveState inner;
            MoveState* outer = state_;
            state_ = &inner;
            if (l->bodyExpr) expr(l->bodyExpr, true);
            else if (l->bodyBlock) block(l->bodyBlock, true);
            state_ = outer;
            return;
        }
        case ASTNodeKind::ErrorPropExpr: expr(e->as<ErrorPropExpr>()->inner, true); return;
        case ASTNodeKind::NullCoalesceExpr: {
            auto* n = e->as<NullCoalesceExpr>();
            expr(n->left, true);
            MoveState before = *state_;
            expr(n->right, true);
            *state_ = merge(before, *state_);
            return;
        }
        case ASTNodeKind::SafeCallExpr: {
            auto* s = e->as<SafeCallExpr>();
            expr(s->base, false);
            for (auto& a : s->args) expr(a.value, true);
            return;
        }
        default: return;       // literals, type queries, implicit members, ...
        }
    }

    // `x = v` re-initialises a whole variable; assigning to a field only needs the variable alive.
    void assignTo(ExprNode* target, ExprNode* at) {
        (void)at;
        Entity* en = rootLocal(target);
        if (en) { state_->moved.erase(en); return; }
        expr(target, false);
    }

    void callExpr(CallExpr* c, ExprNode* e) {
        const Res kind = (Res)e->sem.kind;
        if (kind == Res::CallBuiltin && !c->callee->is(ASTNodeKind::MemberExpr)) {   // panic / assert
            for (auto& a : c->args) expr(a.value, false);
            return;
        }
        if (kind == Res::CallMethod || kind == Res::CallBuiltin) {
            auto* m = c->callee->as<MemberExpr>();
            Entity* me = e->sem.entity;
            bool byValueSelf = kind == Res::CallMethod && me && me->selfMode == 1;
            const Type* bt = m->base->sem.type;
            const Type* agg = bt;
            while (agg && (agg->kind == TypeKind::Ref || agg->kind == TypeKind::Owned || agg->kind == TypeKind::Shared)) agg = agg->elem;
            if (kind == CallBuiltin_consumes(e) && agg && isMoveOnly(agg) && bt == agg) byValueSelf = true;
            if (byValueSelf && agg && isMoveOnly(agg) && bt == agg) {
                expr(m->base, true);
            } else {
                expr(m->base, false);
            }
            for (auto& a : c->args) {
                bool owned = true;
                if (kind == Res::CallBuiltin) {
                    Bi id = (Bi)e->sem.index;
                    owned = ((id == Bi::ListPush || id == Bi::ListInsert) && &a == &c->args.back()) ||
                            id == Bi::OptUnwrapOr || id == Bi::ResUnwrapOr || id == Bi::MapInsert || id == Bi::SetAdd;
                }
                expr(a.value, owned);
            }
            return;
        }
        if (kind == Res::CallIndirect) expr(c->callee, false);
        for (auto& a : c->args) expr(a.value, kind != Res::CallConvert);
    }

    static Res CallBuiltin_consumes(ExprNode* e) {
        switch ((Bi)e->sem.index) {
        case Bi::OptUnwrap: case Bi::OptUnwrapOr: case Bi::OptExpect:
        case Bi::ResUnwrap: case Bi::ResUnwrapOr: case Bi::ResExpect: case Bi::ResOk: case Bi::ResErr:
            return Res::CallBuiltin;
        default: return Res::None;
        }
    }

    // ── statements ────────────────────────────────────────────────────────────

    void block(BlockStmt* b, bool valueBlock = false) {
        for (auto* s : b->stmts) stmt(s);
        if (b->trailingExpr) expr(b->trailingExpr, valueBlock);
    }

    void matchArms(ExprNode* subject, const std::vector<MatchArm*>& arms, bool asExpr) {
        expr(subject, false);
        MoveState start = *state_;
        MoveState out; out.dead = true;
        for (auto* arm : arms) {
            *state_ = start;
            if (arm->guard) expr(arm->guard, false);
            if (arm->bodyExpr) expr(arm->bodyExpr, asExpr);
            else if (arm->bodyBlock) block(arm->bodyBlock, asExpr);
            out = merge(out, *state_);
        }
        *state_ = arms.empty() ? start : out;
    }

    // Loops run their body twice so a move in one iteration is seen by the next.
    template <typename F>
    void loopBody(F&& body) {
        MoveState start = *state_;
        bool savedReporting = reporting_;
        reporting_ = false;                       // first pass only collects the moves
        MoveState scratch = start;
        MoveState* saved = state_;
        state_ = &scratch;
        body();
        reporting_ = savedReporting;
        MoveState second = merge(start, scratch);
        second.dead = false;
        state_ = saved;
        *state_ = second;
        reported_.clear();
        body();
        // after the loop: moved if it may have been moved on any path (including zero iterations)
        MoveState after = merge(start, *state_);
        after.dead = false;
        *state_ = after;
    }

    void stmt(StmtNode* s) {
        if (!s) return;
        switch (s->kind()) {
        case ASTNodeKind::VarDeclStmt:
            for (auto& b : s->as<VarDeclStmt>()->bindings) {
                if (b.initializer) expr(b.initializer, true);
                if (b.entity) state_->moved.erase(b.entity);
            }
            break;
        case ASTNodeKind::ExprStmt: expr(s->as<ExprStmt>()->expr, true); break;
        case ASTNodeKind::BlockStmt: block(s->as<BlockStmt>()); break;
        case ASTNodeKind::UnsafeStmt: block(s->as<UnsafeStmt>()->body); break;
        case ASTNodeKind::LabeledStmt: stmt(s->as<LabeledStmt>()->inner); break;
        case ASTNodeKind::IfStmt: {
            auto* i = s->as<IfStmt>();
            MoveState out; out.dead = true;
            for (auto& br : i->branches) {
                expr(br.condition, false);
                MoveState entry = *state_;
                block(br.body);
                out = merge(out, *state_);
                *state_ = entry;
            }
            if (i->elseBranch) block(i->elseBranch);
            *state_ = merge(out, *state_);
            break;
        }
        case ASTNodeKind::WhileStmt: {
            auto* w = s->as<WhileStmt>();
            loopBody([&] { expr(w->condition, false); block(w->body); });
            break;
        }
        case ASTNodeKind::DoWhileStmt: {
            auto* w = s->as<DoWhileStmt>();
            loopBody([&] { block(w->body); expr(w->condition, false); });
            break;
        }
        case ASTNodeKind::LoopStmt: loopBody([&] { block(s->as<LoopStmt>()->body); }); break;
        case ASTNodeKind::ForCStmt: {
            auto* f = s->as<ForCStmt>();
            if (f->init) stmt(f->init);
            loopBody([&] { if (f->condition) expr(f->condition, false); block(f->body); if (f->step) expr(f->step, false); });
            break;
        }
        case ASTNodeKind::ForStmt: {
            auto* f = s->as<ForStmt>();
            if (f->iterable && !f->iterable->is(ASTNodeKind::RangeExpr)) expr(f->iterable, false);
            else if (f->iterable) {
                auto* r = f->iterable->as<RangeExpr>();
                expr(r->start, false); expr(r->end, false);
                if (f->stepExpr) expr(f->stepExpr, false);
            }
            loopBody([&] { block(f->body); });
            break;
        }
        case ASTNodeKind::MatchStmt: {
            auto* m = s->as<MatchStmt>();
            matchArms(m->subject, m->arms, false);
            break;
        }
        case ASTNodeKind::ReturnStmt:
            if (s->as<ReturnStmt>()->value) expr(s->as<ReturnStmt>()->value, true);
            state_->dead = true;
            break;
        case ASTNodeKind::StopStmt: case ASTNodeKind::SkipStmt:
            state_->dead = true;
            break;
        case ASTNodeKind::DeferStmt: expr(s->as<DeferStmt>()->expr, true); break;
        default: break;
        }
    }
};

} // namespace

bool Checker::checkMoves() {
    MoveChecker mc(diags_, prog_);
    return mc.run();
}

} // namespace vex::sema
