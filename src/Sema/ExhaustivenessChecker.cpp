#include "vex/Sema/ExhaustivenessChecker.h"
#include "vex/AST/ASTVisitor.h"
#include "vex/Core/DiagnosticIDs.h"
#include <algorithm>
namespace vex {
namespace {
bool wildcard(const PatternNode* p) {
    if (!p) return false;
    if (p->isa<WildcardPattern>() || p->isa<BindingPattern>()) return true;
    if (p->isa<OrPattern>()) {
        for (auto* a : p->as<OrPattern>()->alternatives) if (wildcard(a)) return true;
    }
    if (p->isa<GuardPattern>()) return false; // a guard cannot cover all values
    return false;
}
void flatten(const PatternNode* p, std::vector<const PatternNode*>& out) {
    if (!p) return;
    if (p->isa<OrPattern>()) for (auto* a : p->as<OrPattern>()->alternatives) flatten(a, out);
    else out.push_back(p);
}
}
bool ExhaustivenessChecker::run(ModuleDecl* mod) {
    if (!mod) return true;
    struct Walker final : ASTVisitor {
        ExhaustivenessChecker& owner;
        explicit Walker(ExhaustivenessChecker& o) : owner(o) {}
        void visitMatchExpr(MatchExpr* n) override { owner.checkMatch(n); ASTVisitor::visitMatchExpr(n); }
        void visitMatchStmt(MatchStmt* n) override { owner.checkMatchStmt(n); ASTVisitor::visitMatchStmt(n); }
    } walker(*this);
    walker.visit(static_cast<DeclNode*>(mod));
    return !ctx_.diags().hasErrors();
}
bool ExhaustivenessChecker::checkMatch(MatchExpr* m) {
    if (!m) return true;
    std::vector<PatternNode*> patterns; for (auto* arm : m->arms) if (arm) patterns.push_back(arm->pattern);
    if (isExhaustive(nullptr, patterns)) return true;
    ctx_.diags().emitSimple(DiagID::FLOW_NonExhaustiveMatch, m->location(),
                            "non-exhaustive match expression; add a wildcard arm or cover every case");
    return false;
}
bool ExhaustivenessChecker::checkMatchStmt(MatchStmt* m) {
    if (!m) return true;
    std::vector<PatternNode*> patterns; for (auto* arm : m->arms) if (arm) patterns.push_back(arm->pattern);
    if (isExhaustive(nullptr, patterns)) return true;
    ctx_.diags().emitSimple(DiagID::FLOW_NonExhaustiveMatch, m->location(),
                            "non-exhaustive match statement; add a wildcard arm or cover every case");
    return false;
}
bool ExhaustivenessChecker::isExhaustive(TypeNode* ty, const std::vector<PatternNode*>& patterns) {
    if (hasWildcard(patterns)) return true;
    std::vector<const PatternNode*> flat; for (auto* p : patterns) flatten(p, flat);
    for (const auto* p : flat) {
        if (p->isa<EnumPattern>()) {
            const auto* ep = p->as<EnumPattern>();
            Symbol* sym = ep->enumName.empty() ? nullptr : ctx_.symbols().lookup(ep->enumName);
            if (sym && sym->decl() && sym->decl()->isa<EnumDecl>()) return coversEnum(sym->decl()->as<EnumDecl>(), patterns);
        }
    }
    bool sawBool = false;
    for (const auto* p : flat) if (p->isa<LiteralPattern>() && p->as<LiteralPattern>()->literal &&
        p->as<LiteralPattern>()->literal->isa<BoolLitExpr>()) sawBool = true;
    if (sawBool) return coversBool(patterns);
    return coversInt(ty, patterns);
}
bool ExhaustivenessChecker::coversEnum(EnumDecl* e, const std::vector<PatternNode*>& patterns) {
    if (!e) return false;
    std::vector<std::string> missing;
    for (auto* v : e->variants) {
        bool found = false;
        for (auto* p : patterns) {
            std::vector<const PatternNode*> flat; flatten(p, flat);
            for (const auto* q : flat) if (q->isa<EnumPattern>() && q->as<EnumPattern>()->name == v->name) found = true;
        }
        if (!found) missing.emplace_back(v->name);
    }
    return missing.empty();
}
bool ExhaustivenessChecker::coversBool(const std::vector<PatternNode*>& patterns) {
    bool t = false, f = false;
    for (auto* p : patterns) {
        std::vector<const PatternNode*> flat; flatten(p, flat);
        for (const auto* q : flat) if (q->isa<LiteralPattern>()) {
            auto* lit = q->as<LiteralPattern>()->literal;
            if (lit && lit->isa<BoolLitExpr>()) {
                if (lit->as<BoolLitExpr>()->value) t = true; else f = true;
            }
        }
    }
    return t && f;
}
bool ExhaustivenessChecker::coversInt(TypeNode*, const std::vector<PatternNode*>&) { return false; }
bool ExhaustivenessChecker::hasWildcard(const std::vector<PatternNode*>& pats) {
    for (auto* p : pats) if (wildcard(p)) return true;
    return false;
}
void ExhaustivenessChecker::reportMissingVariants(MatchExpr* m, const std::vector<std::string>& missing) {
    std::string msg = "missing match cases: ";
    for (size_t i = 0; i < missing.size(); ++i) { if (i) msg += ", "; msg += missing[i]; }
    ctx_.diags().emitSimple(DiagID::FLOW_NonExhaustiveMatch, m ? m->location() : SourceLocation::invalid(), msg);
}
} // namespace vex
