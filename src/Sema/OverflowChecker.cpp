#include "vex/Sema/OverflowChecker.h"
#include "vex/Core/DiagnosticIDs.h"
#include <limits>
namespace vex {
bool OverflowChecker::run(ModuleDecl* mod) {
    if (!mod) return false;
    for (auto* d:mod->decls) if (d && d->isa<FnDecl>() && d->as<FnDecl>()->body) {
        auto* b=d->as<FnDecl>()->body; for (auto* s:b->stmts) if (s && s->isa<ExprStmt>()) checkExpr(s->as<ExprStmt>()->expr); if (b->trailingExpr) checkExpr(b->trailingExpr);
    }
    return !ctx_.diags().hasErrors();
}
bool OverflowChecker::checkExpr(ExprNode* e) {
    if (!e) return true;
    switch (e->kind()) {
        case ASTNodeKind::IntLitExpr: return checkLiteral(e->as<IntLitExpr>());
        case ASTNodeKind::BinaryExpr: return checkBinary(e->as<BinaryExpr>());
        case ASTNodeKind::UnaryExpr: return checkUnary(e->as<UnaryExpr>());
        case ASTNodeKind::CastExpr: return checkCast(e->as<CastExpr>());
        default: return true;
    }
}
bool OverflowChecker::checkBinary(BinaryExpr* e) { return checkExpr(e->left)&&checkExpr(e->right); }
bool OverflowChecker::checkUnary(UnaryExpr* e) { return checkExpr(e->operand); }
bool OverflowChecker::checkLiteral(IntLitExpr* e) {
    if (!e) return true; uint64_t max=std::numeric_limits<uint64_t>::max();
    switch(e->suffix) { case IntSuffix::u8: max=255; break; case IntSuffix::u16: max=65535; break; case IntSuffix::u32: max=std::numeric_limits<uint32_t>::max(); break; case IntSuffix::u: case IntSuffix::u64: case IntSuffix::u128: max=std::numeric_limits<uint64_t>::max(); break; case IntSuffix::i8: max=127; break; case IntSuffix::i16: max=32767; break; case IntSuffix::i32: max=std::numeric_limits<int32_t>::max(); break; case IntSuffix::i64: case IntSuffix::i128: case IntSuffix::L: case IntSuffix::None: max=std::numeric_limits<int64_t>::max(); break; }
    if (e->value>max) { ctx_.diags().emitSimple(DiagID::TYPE_IntLiteralTooBig,e->location(),"integer literal does not fit its declared type"); return false; }
    return true;
}
bool OverflowChecker::checkCast(CastExpr* e) { return e ? checkExpr(e->expr) : true; }
}
