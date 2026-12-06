#include "vex/Sema/OverflowChecker.h"
#include "vex/Core/DiagnosticIDs.h"
#include <limits>
#include <algorithm>
#include <string>
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/StringRef.h"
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
    if (!e) return true;
    unsigned bits = 63; bool isUnsigned = false;
    switch(e->suffix) {
      case IntSuffix::u8: bits=8; isUnsigned=true; break; case IntSuffix::u16: bits=16; isUnsigned=true; break;
      case IntSuffix::u32: bits=32; isUnsigned=true; break; case IntSuffix::u: case IntSuffix::u64: bits=64; isUnsigned=true; break;
      case IntSuffix::u128: bits=128; isUnsigned=true; break; case IntSuffix::i8: bits=8; break; case IntSuffix::i16: bits=16; break;
      case IntSuffix::i32: bits=32; break; case IntSuffix::i64: case IntSuffix::L: case IntSuffix::None: bits=64; break; case IntSuffix::i128: bits=128; break;
    }
    const unsigned limitBits = isUnsigned ? bits : bits - 1;
    // APInt computes the exact number of significant bits, including for
    // values far beyond 64/128 bits; this avoids decimal digit-count
    // approximations such as accepting 10^19 as an i64.
    std::string digits(e->spelling.empty() ? std::to_string(e->value) : std::string(e->spelling));
    digits.erase(std::remove(digits.begin(), digits.end(), '_'), digits.end());
    const unsigned needed = llvm::APInt::getBitsNeeded(llvm::StringRef(digits), e->base);
    const bool overflow = needed > limitBits;
    if (overflow) { ctx_.diags().emitSimple(DiagID::TYPE_IntLiteralTooBig,e->location(),"integer literal does not fit its declared type"); return false; }
    return true;
}
bool OverflowChecker::checkCast(CastExpr* e) { return e ? checkExpr(e->expr) : true; }
}
