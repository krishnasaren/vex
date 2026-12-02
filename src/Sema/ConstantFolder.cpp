#include "vex/Sema/ConstantFolder.h"
#include "vex/Lexer/TokenKind.h"
#include <limits>
namespace vex {
bool ConstantFolder::run(ModuleDecl* mod) {
    if (!mod) return false;
    for (auto* d:mod->decls) if (d && d->isa<VarDecl>()) { auto* v=d->as<VarDecl>(); if (v->initializer) v->initializer=fold(v->initializer); }
    return !ctx_.diags().hasErrors();
}
bool ConstantFolder::isConstant(ExprNode* e) const {
    if (!e) return false;
    if (e->isa<IntLitExpr>()||e->isa<FloatLitExpr>()||e->isa<StringLitExpr>()||e->isa<CharLitExpr>()||e->isa<BoolLitExpr>()||e->isa<NullLitExpr>()) return true;
    if (e->isa<BinaryExpr>()) { auto* n=e->as<BinaryExpr>(); return isConstant(n->left)&&isConstant(n->right); }
    if (e->isa<UnaryExpr>()) return isConstant(e->as<UnaryExpr>()->operand);
    return false;
}
ExprNode* ConstantFolder::fold(ExprNode* e) {
    if (!e || !isConstant(e)) return e;
    if (e->isa<BinaryExpr>()) return foldBinary(e->as<BinaryExpr>());
    if (e->isa<UnaryExpr>()) return foldUnary(e->as<UnaryExpr>());
    return e;
}
ExprNode* ConstantFolder::foldBinary(BinaryExpr* e) {
    auto* l=fold(e->left); auto* r=fold(e->right);
    if (!l->isa<IntLitExpr>() || !r->isa<IntLitExpr>()) return e;
    uint64_t a=l->as<IntLitExpr>()->value,b=r->as<IntLitExpr>()->value,out=0;
    switch (e->op) { case TokenKind::Plus: out=a+b; break; case TokenKind::Minus: out=a-b; break; case TokenKind::Star: out=a*b; break; case TokenKind::Slash: if (!b) return e; out=a/b; break; case TokenKind::Percent: if (!b) return e; out=a%b; break; default: return e; }
    return ctx_.astCtx().make<IntLitExpr>(e->location(),out,IntSuffix::None,10);
}
ExprNode* ConstantFolder::foldUnary(UnaryExpr* e) {
    auto* v=fold(e->operand); if (!v->isa<IntLitExpr>()) return e;
    auto value=v->as<IntLitExpr>()->value;
    switch (e->op) { case TokenKind::Minus: if (value>static_cast<uint64_t>(std::numeric_limits<int64_t>::max())+1) return e; value=static_cast<uint64_t>(-static_cast<int64_t>(value)); break; case TokenKind::Tilde: value=~value; break; default: return e; }
    return ctx_.astCtx().make<IntLitExpr>(e->location(),value,v->as<IntLitExpr>()->suffix,v->as<IntLitExpr>()->base);
}
ExprNode* ConstantFolder::foldCast(CastExpr* e) { return e; }
ExprNode* ConstantFolder::foldConditional(IfExpr* e) { return e; }
}
