// src/Sema/Check/CheckStmt.cpp — statements, patterns, exhaustiveness, return analysis.
#include "vex/Sema/Checker.h"

#include <algorithm>

namespace vex::sema {

static const Type* stripRefs(const Type* t) {
    while (t && (t->kind == TypeKind::Ref || t->kind == TypeKind::Owned || t->kind == TypeKind::Shared)) t = t->elem;
    return t;
}

// ── blocks ────────────────────────────────────────────────────────────────────

void Checker::checkBlock(BlockStmt* b, bool newScope, const Type* expectedTail) {
    if (newScope) pushScope();
    for (auto* s : b->stmts) checkStmt(s);
    if (b->trailingExpr) check(b->trailingExpr, expectedTail);
    if (newScope) popScope();
}

// ── return analysis ───────────────────────────────────────────────────────────

static bool containsStop(StmtNode* s);
static bool blockContainsStop(BlockStmt* b) {
    if (!b) return false;
    for (auto* s : b->stmts) if (containsStop(s)) return true;
    return false;
}
static bool containsStop(StmtNode* s) {
    if (!s) return false;
    switch (s->kind()) {
    case ASTNodeKind::StopStmt:    return true;
    case ASTNodeKind::BlockStmt:   return blockContainsStop(s->as<BlockStmt>());
    case ASTNodeKind::IfStmt: {
        auto* i = s->as<IfStmt>();
        for (auto& br : i->branches) if (blockContainsStop(br.body)) return true;
        return blockContainsStop(i->elseBranch);
    }
    case ASTNodeKind::MatchStmt:
        for (auto* a : s->as<MatchStmt>()->arms) if (blockContainsStop(a->bodyBlock)) return true;
        return false;
    case ASTNodeKind::LabeledStmt: return containsStop(s->as<LabeledStmt>()->inner);
    case ASTNodeKind::WhileStmt:   return blockContainsStop(s->as<WhileStmt>()->body);
    case ASTNodeKind::ForStmt:     return blockContainsStop(s->as<ForStmt>()->body);
    case ASTNodeKind::LoopStmt:    return blockContainsStop(s->as<LoopStmt>()->body);
    default: return false;
    }
}

bool Checker::alwaysReturns(StmtNode* s) const {
    if (!s) return false;
    switch (s->kind()) {
    case ASTNodeKind::ReturnStmt: return true;
    case ASTNodeKind::BlockStmt:  return blockAlwaysReturns(s->as<BlockStmt>());
    case ASTNodeKind::ExprStmt: {
        auto* t = s->as<ExprStmt>()->expr->sem.type;
        return t && t->isNever();
    }
    case ASTNodeKind::IfStmt: {
        auto* i = s->as<IfStmt>();
        if (!i->elseBranch || !blockAlwaysReturns(i->elseBranch)) return false;
        for (auto& br : i->branches) if (!blockAlwaysReturns(br.body)) return false;
        return true;
    }
    case ASTNodeKind::MatchStmt: {
        auto* m = s->as<MatchStmt>();
        if (m->arms.empty()) return false;
        for (auto* a : m->arms) {
            if (a->bodyBlock) { if (!blockAlwaysReturns(a->bodyBlock)) return false; }
            else if (a->bodyExpr) { auto* t = a->bodyExpr->sem.type; if (!t || !t->isNever()) return false; }
            else return false;
        }
        return true;
    }
    case ASTNodeKind::LoopStmt:    return !blockContainsStop(s->as<LoopStmt>()->body);
    case ASTNodeKind::LabeledStmt: return alwaysReturns(s->as<LabeledStmt>()->inner);
    case ASTNodeKind::UnsafeStmt:  return blockAlwaysReturns(s->as<UnsafeStmt>()->body);
    default: return false;
    }
}

bool Checker::blockAlwaysReturns(BlockStmt* b) const {
    if (!b) return false;
    for (auto* s : b->stmts) if (alwaysReturns(s)) return true;
    if (b->trailingExpr && b->trailingExpr->sem.type && b->trailingExpr->sem.type->isNever()) return true;
    return false;
}

// ── statements ────────────────────────────────────────────────────────────────

void Checker::checkStmt(StmtNode* s) {
    switch (s->kind()) {
    case ASTNodeKind::VarDeclStmt: checkVarDecl(s->as<VarDeclStmt>()); break;
    case ASTNodeKind::ExprStmt:    check(s->as<ExprStmt>()->expr, nullptr); break;
    case ASTNodeKind::BlockStmt:   checkBlock(s->as<BlockStmt>(), true); break;

    case ASTNodeKind::IfStmt: {
        auto* i = s->as<IfStmt>();
        for (auto& br : i->branches) {
            if (br.ifLetPattern) {
                pushScope();
                const Type* st = check(br.condition, nullptr);
                checkPattern(br.ifLetPattern, st, false);
                checkBlock(br.body, true);
                popScope();
                continue;
            }
            checkCoerce(br.condition, T_.boolTy(), "condition");
            checkBlock(br.body, true);
        }
        if (i->elseBranch) checkBlock(i->elseBranch, true);
        break;
    }
    case ASTNodeKind::WhileStmt: {
        auto* w = s->as<WhileStmt>();
        pushScope();
        if (w->whileLetPat) {
            const Type* st = check(w->condition, nullptr);
            checkPattern(w->whileLetPat, st, false);
        } else {
            checkCoerce(w->condition, T_.boolTy(), "condition");
        }
        ++fn_->loopDepth;
        if (!w->label.empty()) fn_->labels.push_back(w->label);
        checkBlock(w->body, true);
        if (!w->label.empty()) fn_->labels.pop_back();
        --fn_->loopDepth;
        popScope();
        break;
    }
    case ASTNodeKind::DoWhileStmt: {
        auto* w = s->as<DoWhileStmt>();
        ++fn_->loopDepth;
        if (!w->label.empty()) fn_->labels.push_back(w->label);
        checkBlock(w->body, true);
        if (!w->label.empty()) fn_->labels.pop_back();
        --fn_->loopDepth;
        checkCoerce(w->condition, T_.boolTy(), "condition");
        break;
    }
    case ASTNodeKind::LoopStmt: {
        auto* l = s->as<LoopStmt>();
        ++fn_->loopDepth;
        if (!l->label.empty()) fn_->labels.push_back(l->label);
        checkBlock(l->body, true);
        if (!l->label.empty()) fn_->labels.pop_back();
        --fn_->loopDepth;
        break;
    }
    case ASTNodeKind::ForStmt:  checkFor(s->as<ForStmt>()); break;
    case ASTNodeKind::ForCStmt: {
        auto* f = s->as<ForCStmt>();
        pushScope();
        if (f->init) checkStmt(f->init);
        if (f->condition) checkCoerce(f->condition, T_.boolTy(), "condition");
        if (f->step) check(f->step, nullptr);
        ++fn_->loopDepth;
        if (!f->label.empty()) fn_->labels.push_back(f->label);
        checkBlock(f->body, true);
        if (!f->label.empty()) fn_->labels.pop_back();
        --fn_->loopDepth;
        popScope();
        break;
    }
    case ASTNodeKind::MatchStmt: checkMatchStmt(s->as<MatchStmt>()); break;

    case ASTNodeKind::ReturnStmt: {
        auto* r = s->as<ReturnStmt>();
        if (!fn_->returnType && fn_->inferReturn) {          // first `return` fixes an unannotated lambda's type
            fn_->returnType = r->value ? check(r->value, nullptr) : T_.voidTy();
            if (r->value && fn_->returnType->kind == TypeKind::Null) fn_->returnType = T_.errorTy();
            break;
        }
        const Type* rt = fn_->returnType ? fn_->returnType : T_.voidTy();
        if (!r->value) {
            if (!rt->isVoid() && !rt->isNever())
                err(DiagID::TYPE_NoReturnValue, s->location(), "this function must return a value of type " + rt->toString());
        } else if (rt->isVoid()) {
            const Type* vt = check(r->value, nullptr);
            if (!vt->isVoid() && !vt->isNever() && !vt->isError())
                err(DiagID::TYPE_VoidReturn, s->location(), "this function returns nothing, but a value of type " + vt->toString() + " is returned");
        } else {
            checkCoerce(r->value, rt, "return value");
            if (Entity* bad = escapingBorrow(r->value, fn_->id))
                err(DiagID::BORROW_ReturnLocalRef, r->value->location(),
                    "this closure borrows the local variable '" + std::string(bad->name) +
                    "' and cannot be returned; capture it with 'copy' or 'move' (RULE L4)");
        }
        break;
    }
    case ASTNodeKind::SkipStmt: {
        auto* k = s->as<SkipStmt>();
        if (fn_->loopDepth == 0) err(DiagID::FLOW_ContinueOutsideLoop, s->location(), "'skip' outside of a loop");
        else if (!k->label.empty() && std::find(fn_->labels.begin(), fn_->labels.end(), k->label) == fn_->labels.end())
            err(DiagID::SEMA_UndefinedName, s->location(), "unknown loop label '" + std::string(k->label) + "'");
        break;
    }
    case ASTNodeKind::StopStmt: {
        auto* k = s->as<StopStmt>();
        if (fn_->loopDepth == 0) err(DiagID::FLOW_BreakOutsideLoop, s->location(), "'stop' outside of a loop");
        else if (!k->label.empty() && std::find(fn_->labels.begin(), fn_->labels.end(), k->label) == fn_->labels.end())
            err(DiagID::SEMA_UndefinedName, s->location(), "unknown loop label '" + std::string(k->label) + "'");
        if (k->value) unsupported(s->location(), "'stop' with a value");
        break;
    }
    case ASTNodeKind::DeferStmt:   check(s->as<DeferStmt>()->expr, nullptr); break;
    case ASTNodeKind::LabeledStmt: {
        auto* l = s->as<LabeledStmt>();
        fn_->labels.push_back(l->label);
        checkStmt(l->inner);
        fn_->labels.pop_back();
        break;
    }
    case ASTNodeKind::UnsafeStmt: {
        bool saved = fn_->inUnsafe;
        fn_->inUnsafe = true;
        checkBlock(s->as<UnsafeStmt>()->body, true);
        fn_->inUnsafe = saved;
        break;
    }
    case ASTNodeKind::DeclStmt:
        unsupported(s->location(), "declarations inside function bodies");
        break;
    case ASTNodeKind::AsmStmt:
        unsupported(s->location(), "inline assembly");
        break;
    default:
        unsupported(s->location(), "this statement");
        break;
    }
}

void Checker::checkVarDecl(VarDeclStmt* v) {
    const bool mut = v->isMutable && !v->isLet && !v->isConst;
    for (auto& b : v->bindings) {
        const Type* declared = b.type ? resolveType(b.type) : nullptr;

        if (b.pattern) {                                       // let (a, b) := f()   /   let { x, y } := p
            if (!b.initializer) { err(DiagID::TYPE_CannotInfer, b.loc, "destructuring needs an initializer"); continue; }
            const Type* t = declared ? checkCoerce(b.initializer, declared, "initializer") : check(b.initializer, nullptr);
            checkPattern(b.pattern, t, mut);
            continue;
        }

        const Type* t = declared;
        if (b.initializer) {
            if (declared) checkCoerce(b.initializer, declared, "initializer of '" + std::string(b.name) + "'");
            else {
                t = check(b.initializer, nullptr);
                if (t->kind == TypeKind::Null) {
                    err(DiagID::TYPE_CannotInfer, b.loc, "cannot infer the type of '" + std::string(b.name) + "' from 'null'; add a type annotation");
                    t = T_.errorTy();
                } else if (t->isVoid()) {
                    err(DiagID::TYPE_Mismatch, b.loc, "cannot bind '" + std::string(b.name) + "' to a value of type void");
                    t = T_.errorTy();
                } else if (t->isNever()) {
                    t = T_.errorTy();
                }
            }
        } else if (!declared) {
            err(DiagID::TYPE_CannotInfer, b.loc, "cannot infer the type of '" + std::string(b.name) + "'; add a type annotation or an initializer");
            t = T_.errorTy();
        }
        if (b.isDiscard) continue;
        // The initializer is checked before the name is declared, so `x := x + 1` refers to the outer x.
        Entity* e = declareLocal(b.name, t, mut, EntityKind::Local, &b, b.loc);
        b.entity = e;
    }
}

void Checker::checkFor(ForStmt* f) {
    pushScope();
    const Type* elemType = nullptr;
    const Type* mapKeyType = nullptr;
    bool borrowedElem = false;

    if (f->iterable && f->iterable->is(ASTNodeKind::RangeExpr)) {
        auto* r = f->iterable->as<RangeExpr>();
        if (!r->start || !r->end) {
            err(DiagID::TYPE_Mismatch, f->iterable->location(), "a 'for' range needs both a start and an end");
        } else {
            const Type* st = nullptr;
            if (r->start->is(ASTNodeKind::IntLitExpr) && !r->end->is(ASTNodeKind::IntLitExpr)) {
                const Type* et = check(r->end, nullptr);
                st = check(r->start, et->isInt() ? et : nullptr);
            } else {
                st = check(r->start, nullptr);
                const Type* et = check(r->end, st->isInt() ? st : nullptr);
                if (!st->isError() && !et->isError() && st != et) {
                    if (isImplicitlyConvertible(et, st)) r->end = coerce(r->end, st);
                    else if (isImplicitlyConvertible(st, et)) { r->start = coerce(r->start, et); st = et; }
                    else err(DiagID::TYPE_Mismatch, f->iterable->location(), "range bounds have different types: " + st->toString() + " and " + et->toString());
                }
            }
            if (!st->isError() && !st->isInt() && st->kind != TypeKind::Char) {
                err(DiagID::TYPE_Mismatch, f->iterable->location(), "can only iterate over integer ranges, found " + st->toString());
                st = T_.errorTy();
            }
            elemType = st;
            r->sem.type = st;
            if (f->stepExpr) checkCoerce(f->stepExpr, st->isError() ? T_.i64Ty() : st, "range step");
        }
    } else if (f->iterable) {
        if (f->stepExpr) err(DiagID::TYPE_Mismatch, f->stepExpr->location(), "'step' is only valid on ranges");
        const Type* it = check(f->iterable, nullptr);
        const Type* base = stripRefs(it);
        if (it->isError()) elemType = T_.errorTy();
        else switch (base->kind) {
        case TypeKind::Array: case TypeKind::List: case TypeKind::Slice: elemType = base->elem; borrowedElem = true; break;
        case TypeKind::Str:   elemType = T_.u8Ty(); break;
        case TypeKind::Set:   elemType = base->elem; borrowedElem = true; break;
        case TypeKind::Map:
            if (f->indexVar.empty() || f->valueVar.empty()) {
                err(DiagID::TYPE_Mismatch, f->iterable->location(), "iterate a map with two names: for key, value in map");
                elemType = T_.errorTy();
            } else {
                elemType = base->elem;                      // the value
                mapKeyType = base->key;
                borrowedElem = true;
            }
            break;
        default:
            err(DiagID::TYPE_Mismatch, f->iterable->location(), "cannot iterate over a value of type " + it->toString());
            elemType = T_.errorTy();
        }
    }
    if (!elemType) elemType = T_.errorTy();

    if (f->pattern) {
        checkPattern(f->pattern, elemType, false);
    } else if (!f->valueVar.empty()) {
        Entity* e = declareLocal(f->valueVar, elemType, false, EntityKind::Local, f, f->location());
        e->isBorrowedBinding = borrowedElem && needsDrop(elemType);
    }
    if (!f->indexVar.empty()) {
        // `for i, x in list` — the first name is the position
        Entity* ie = declareLocal(f->indexVar, mapKeyType ? mapKeyType : T_.i64Ty(), false, EntityKind::Local,
                                  reinterpret_cast<const char*>(f) + 1, f->location());
        if (mapKeyType) ie->isBorrowedBinding = needsDrop(mapKeyType);
    }

    ++fn_->loopDepth;
    if (!f->label.empty()) fn_->labels.push_back(f->label);
    checkBlock(f->body, true);
    if (!f->label.empty()) fn_->labels.pop_back();
    --fn_->loopDepth;
    popScope();
}

void Checker::checkMatchStmt(MatchStmt* m) {
    const Type* st = check(m->subject, nullptr);
    for (auto* arm : m->arms) {
        pushScope();
        checkPattern(arm->pattern, st, false);
        if (arm->guard) checkCoerce(arm->guard, T_.boolTy(), "match guard");
        if (arm->bodyExpr) check(arm->bodyExpr, nullptr);
        else if (arm->bodyBlock) checkBlock(arm->bodyBlock, false);
        popScope();
    }
    checkExhaustive(st, m->arms, m->location());
}

// ── patterns ──────────────────────────────────────────────────────────────────

static bool isIrrefutable(PatternNode* p) {
    if (!p) return false;
    switch (p->kind()) {
    case ASTNodeKind::WildcardPattern:
    case ASTNodeKind::BindingPattern:
        return true;
    case ASTNodeKind::TuplePattern:
        for (auto* e : p->as<TuplePattern>()->elements) if (!isIrrefutable(e)) return false;
        return true;
    case ASTNodeKind::StructPattern:
        for (auto& f : p->as<StructPattern>()->fields)
            if (f.pattern && !isIrrefutable(f.pattern)) return false;
        return true;
    case ASTNodeKind::OrPattern:
        for (auto* a : p->as<OrPattern>()->alternatives) if (isIrrefutable(a)) return true;
        return false;
    default: return false;
    }
}

void Checker::checkPattern(PatternNode* p, const Type* subject, bool bindMutable) {
    if (!p) return;
    p->sem.type = subject;
    // A pattern other than `null` / `_` matched against `T?` matches only a non-null value
    // and applies to the payload (RULE C3: `if let x = maybe`, `let v => ...`).
    if (subject->isOptional() && !p->is(ASTNodeKind::WildcardPattern) && !p->is(ASTNodeKind::OrPattern) &&
        !p->is(ASTNodeKind::GuardPattern) &&
        !(p->is(ASTNodeKind::LiteralPattern) && p->as<LiteralPattern>()->literal->is(ASTNodeKind::NullLitExpr))) {
        p->sem.kind = 1;
        subject = subject->elem;
    }
    switch (p->kind()) {
    case ASTNodeKind::WildcardPattern: break;
    case ASTNodeKind::BindingPattern: {
        auto* b = p->as<BindingPattern>();
        Entity* e = declareLocal(b->name, subject, bindMutable || b->isMutable, EntityKind::Local, p, p->location());
        p->sem.entity = e;
        break;
    }
    case ASTNodeKind::LiteralPattern: {
        auto* l = p->as<LiteralPattern>();
        if (l->literal->is(ASTNodeKind::NullLitExpr)) {
            if (!subject->isOptional()) err(DiagID::TYPE_NullableRequired, p->location(), "'null' pattern needs an optional subject, found " + subject->toString());
            l->literal->sem.type = subject;
        } else {
            checkCoerce(l->literal, subject, "pattern literal");
        }
        break;
    }
    case ASTNodeKind::RangePattern: {
        auto* r = p->as<RangePattern>();
        if (!subject->isInt() && subject->kind != TypeKind::Char && !subject->isError())
            err(DiagID::TYPE_Mismatch, p->location(), "range patterns need an integer or char subject, found " + subject->toString());
        if (r->lo) checkCoerce(r->lo, subject, "range pattern");
        if (r->hi) checkCoerce(r->hi, subject, "range pattern");
        break;
    }
    case ASTNodeKind::OrPattern: {
        auto* o = p->as<OrPattern>();
        for (auto* a : o->alternatives) {
            std::vector<std::string_view> before;
            checkPattern(a, subject, bindMutable);
        }
        break;
    }
    case ASTNodeKind::TuplePattern: {
        auto* tp = p->as<TuplePattern>();
        const Type* base = stripRefs(subject);
        if (base->kind != TypeKind::Tuple || base->elems.size() != tp->elements.size()) {
            if (!subject->isError())
                err(DiagID::TYPE_Mismatch, p->location(), "tuple pattern with " + std::to_string(tp->elements.size()) + " elements does not match " + subject->toString());
            for (auto* e : tp->elements) checkPattern(e, T_.errorTy(), bindMutable);
            break;
        }
        for (size_t i = 0; i < tp->elements.size(); ++i) checkPattern(tp->elements[i], base->elems[i], bindMutable);
        break;
    }
    case ASTNodeKind::StructPattern: {
        auto* sp = p->as<StructPattern>();
        const Type* base = stripRefs(subject);
        AggInfo* a = aggOf(base);
        if (!a || !base->isStruct()) {
            if (!subject->isError()) err(DiagID::TYPE_Mismatch, p->location(), "struct pattern does not match " + subject->toString());
            break;
        }
        resolveAgg(a);
        if (!sp->typeName.empty() && sp->typeName != a->name)
            err(DiagID::TYPE_Mismatch, p->location(), "pattern names '" + std::string(sp->typeName) + "' but the value is a '" + std::string(a->name) + "'");
        for (auto& f : sp->fields) {
            if (f.isIgnoreRest) continue;
            const FieldInfo* fi = a->field(f.fieldName);
            if (!fi) { err(DiagID::TYPE_UnknownMember, f.loc, "struct '" + std::string(a->name) + "' has no field '" + std::string(f.fieldName) + "'"); continue; }
            if (f.pattern) {
                checkPattern(f.pattern, fi->type, bindMutable);
            } else {
                // `{ x }` binds a variable named like the field
                Entity* e = declareLocal(f.fieldName, fi->type, bindMutable, EntityKind::Local, &f, f.loc);
                (void)e;
            }
        }
        break;
    }
    case ASTNodeKind::EnumPattern: {
        auto* ep = p->as<EnumPattern>();
        const Type* base = stripRefs(subject);
        AggInfo* a = aggOf(base);
        if (!a || !base->isEnum()) {
            if (!subject->isError()) err(DiagID::TYPE_Mismatch, p->location(), "enum pattern '" + std::string(ep->name) + "' does not match " + subject->toString());
            break;
        }
        resolveAgg(a);
        if (!ep->enumName.empty() && ep->enumName != a->name)
            err(DiagID::TYPE_Mismatch, p->location(), "pattern names enum '" + std::string(ep->enumName) + "' but the value is a '" + std::string(a->name) + "'");
        const VariantInfo* v = a->variant(ep->name);
        if (!v) { err(DiagID::TYPE_UnknownMember, p->location(), "enum '" + std::string(a->name) + "' has no variant '" + std::string(ep->name) + "'"); break; }
        p->sem.index = v->index;
        if (ep->fields.size() != v->payload.size() && !(ep->fields.empty() && v->payload.empty())) {
            err(DiagID::TYPE_WrongArgCount, p->location(), "variant '" + std::string(v->name) + "' has " + std::to_string(v->payload.size()) + " field(s), the pattern has " + std::to_string(ep->fields.size()));
            break;
        }
        for (size_t i = 0; i < ep->fields.size(); ++i) {
            auto& fp = ep->fields[i];
            size_t idx = i;
            if (fp.isNamed) {
                idx = v->payload.size();
                for (size_t k = 0; k < v->payloadNames.size(); ++k) if (v->payloadNames[k] == fp.name) idx = k;
                if (idx == v->payload.size()) { err(DiagID::TYPE_UnknownMember, fp.loc, "variant '" + std::string(v->name) + "' has no field '" + std::string(fp.name) + "'"); continue; }
            }
            checkPattern(fp.pattern, v->payload[idx], bindMutable);
        }
        break;
    }
    case ASTNodeKind::GuardPattern: {
        auto* g = p->as<GuardPattern>();
        checkPattern(g->inner, subject, bindMutable);
        checkCoerce(g->guard, T_.boolTy(), "pattern guard");
        break;
    }
    default:
        unsupported(p->location(), "this pattern");
        break;
    }
}

// ── exhaustiveness ────────────────────────────────────────────────────────────

void Checker::checkExhaustive(const Type* subject, const std::vector<MatchArm*>& arms, SourceLocation loc) {
    if (subject->isError()) return;
    const Type* base = stripRefs(subject);

    // Collect unguarded arm patterns, flattening or-patterns.
    std::vector<PatternNode*> pats;
    std::function<void(PatternNode*)> add = [&](PatternNode* p) {
        if (!p) return;
        if (p->is(ASTNodeKind::OrPattern)) { for (auto* a : p->as<OrPattern>()->alternatives) add(a); return; }
        pats.push_back(p);
    };
    for (auto* arm : arms) {
        if (arm->guard) continue;
        if (arm->pattern && arm->pattern->is(ASTNodeKind::GuardPattern)) continue;
        add(arm->pattern);
    }
    if (base->isOptional()) {
        bool hasNull = false, hasSome = false;
        for (auto* p : pats) {
            if (p->is(ASTNodeKind::WildcardPattern)) { hasNull = hasSome = true; continue; }
            if (p->is(ASTNodeKind::LiteralPattern) && p->as<LiteralPattern>()->literal->is(ASTNodeKind::NullLitExpr)) { hasNull = true; continue; }
            if (isIrrefutable(p)) hasSome = true;
        }
        if (hasNull && hasSome) return;
        err(DiagID::FLOW_NonExhaustiveMatch, loc, std::string("non-exhaustive match on an optional: missing ") + (hasNull ? "a non-null case" : "'null'"));
        return;
    }

    for (auto* p : pats) if (isIrrefutable(p)) return;

    if (base->isBool()) {
        bool t = false, f = false;
        for (auto* p : pats)
            if (p->is(ASTNodeKind::LiteralPattern)) {
                auto* lit = p->as<LiteralPattern>()->literal;
                if (lit->is(ASTNodeKind::BoolLitExpr)) (lit->as<BoolLitExpr>()->value ? t : f) = true;
            }
        if (t && f) return;
        err(DiagID::FLOW_NonExhaustiveMatch, loc, std::string("non-exhaustive match: missing ") + (t ? "false" : "true"));
        return;
    }

    if (base->isEnum()) {
        AggInfo* a = aggOf(base);
        if (a) {
            std::vector<bool> covered(a->variants.size(), false);
            for (auto* p : pats) {
                if (!p->is(ASTNodeKind::EnumPattern)) continue;
                auto* ep = p->as<EnumPattern>();
                bool all = true;
                for (auto& f : ep->fields) if (!isIrrefutable(f.pattern)) all = false;
                if (all && p->sem.index < covered.size()) covered[p->sem.index] = true;
            }
            std::string missing;
            for (size_t i = 0; i < covered.size(); ++i)
                if (!covered[i]) { if (!missing.empty()) missing += ", "; missing += std::string(a->variants[i].name); }
            if (missing.empty()) return;
            err(DiagID::FLOW_NonExhaustiveMatch, loc, "non-exhaustive match on '" + std::string(a->name) + "': missing " + missing);
            return;
        }
    }

    err(DiagID::FLOW_NonExhaustiveMatch, loc,
        "non-exhaustive match on " + subject->toString() + "; add a wildcard arm '_ => ...'");
}

} // namespace vex::sema
